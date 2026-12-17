# Planetary & Terrestrial DEM Datasets, Disk Budgets, and Polite Ingestion Plan

*Created 2026-11-13 for `applications/AlienPlanets`. Synthesizes dataset specifications from [`Borg2026`](file:///C:/SoftwareDev/DocParse/results/Borg2026_TerrestrialPlanetsDiffusion.md), [`Goslin2026`](file:///C:/SoftwareDev/DocParse/results/Goslin2026_InfiniteDiffusion_TerrainGeneration.md), [`Jain2026`](file:///C:/SoftwareDev/DocParse/results/Jain2026_Pixels2Peaks_TerrainDiffusion.md), [`BornePons2025`](file:///C:/SoftwareDev/DocParse/results/BornePons2025_MESA_TextDrivenTerrainDiffusion.md), [`Sun2025`](file:///C:/SoftwareDev/DocParse/results/Sun2025_LDDEM_PlanetaryLatentDiffusion.md), and USGS Astropedia / AWS Open Data catalogs.*

---

## 1. Master Inventory of Available Elevation Datasets

For a **Missing Middle** model operating at $\Delta x \in [30\text{ m}, 250\text{ m}]$ (covering landforms of $10^2\text{ m}$ to $2 \times 10^4\text{ m}$), public orbital DEMs already cover Earth, the Moon, Mars, Mercury, Vesta, Ceres, Venus, Pluto/Charon, Enceladus, and targeted regions of Europa, Ganymede, Io, and Titan.

*Verified Host Architecture Note:* USGS's legacy web file server `planetarymaps.usgs.gov/mosaic/*` returns `HTTP 403` to automated non-browser clients. Rather than spoofing browser headers, automated acquisition should query USGS Astrogeology's sanctioned AWS Open Data S3 buckets (**`https://asc-astropedia.s3.us-west-2.amazonaws.com/`** and **`https://astrogeo-ard.s3-us-west-2.amazonaws.com/`**) and **STAC API** (**`https://stac.astrogeology.usgs.gov/api/`**), which return `HTTP 200`/`206` with `Accept-Ranges: bytes` directly.

### 1.1 Non-Earth Planetary, Lunar & Icy-Satellite DEMs

| Body & Regime Archetype | Dataset / Mission Product | Native Resolution | Spatial Coverage | Approx. Raw Size | Primary Public Host |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Moon** *(Airless silicate, saturated craters, mare plains, rilles)* | **`SLDEM2015`** (LRO LOLA + Kaguya TC merge, `Barker et al. 2016`) | `512 ppd` (~`59 m/px`) | $\pm 60^\circ$ lat (`460800 x 184320`) | **~22 GB** GeoTIFF (`256 ppd` ~`118 m/px` is **~8 GB**) | NASA PGDA Portal / `planetarymaps.usgs.gov` (browser download) |
| **Moon** *(Kaguya stereo regional/near-global corpus)* | **Kaguya/SELENE TC USGS v2 DTMs** (STAC `kaguya_terrain_camera_usgs_dtms_v2_equi`) | `~7–10 m/px` | **`118,379` STAC tiles** across equatorial/polar bands | **~50–150 GB** (curated subset) / **~900 GB** full | USGS STAC (`stac.astrogeology.usgs.gov`) & `astrogeo-ard` S3 (`HTTP 206`) |
| **Moon** *(Global poles included)* | **LRO LOLA Global & Polar `LDEM`** (`30 m/px` & `10 m/px` polar, `118–236 m/px` global) | `10–30 m/px` polar; `118–236 m/px` global | Global + `>75° N/S` GeoTIFFs | **~1.95 GB** (`NPole75_30m.tif`), **~2.08 GB** (`SPole75_30m.tif`) | `asc-astropedia.s3.us-west-2.amazonaws.com` (`HTTP 206`) |
| **Moon** *(Micro-to-meso craters & scarps)* | **LROC NAC Stereo DTMs** | `2–5 m/px` | >400 targeted landing/geology sites | **~15–50 GB** (curated subset; e.g., `MOON_LRO_NAC_DEM_89S210E_4mp.tif` `310 MB`) | `asc-astropedia.s3.us-west-2.amazonaws.com` / ASU LROC |
| **Mars** *(Paleo-fluvial valleys, mega-volcanoes, canyons, cratered)* | **`HRSC + MOLA Blended Global DEM v2`** (`Fergason et al. 2018`) | `200 m/px` | Global (`106694 x 53347`) | **~11 GB** GeoTIFF | USGS Astropedia Portal (`astrogeology.usgs.gov`) |
| **Mars** *(Meso-scale valleys, dunes, craters, layered deposits)* | **MRO CTX Controlled USGS DTMs** (STAC `mro_ctx_controlled_usgs_dtms`) | `18–20 m/px` | **`44,628` STAC geoid-adjusted DTMs** | **~50–150 GB** (curated regional subset; ~`6.5 MB`/tile sample) | USGS STAC (`stac.astrogeology.usgs.gov`) & `astrogeo-ard` S3 (`HTTP 206`) |
| **Mars** *(Fine dunes, gullies, polar layered ice)* | **MRO HiRISE Stereo DTMs** (`mro_hirise_socet_dtms`) | `1–2 m/px` | >1,000 targeted sites | **~25–80 GB** (curated subset) | USGS STAC / Univ. of Arizona (`uahirise.org/dtm/`) |
| **Mercury** *(Airless + global lobate thrust scarps)* | **MESSENGER `MDIS + MLA` Global DEM v2** (`MSGR_DEM_USG_SC_I_V02`) | `665 m/px` (`64 ppd`) + `250 m/px` quadrangles | Global + regional | **~506 MB** global GeoTIFF (+ **~4 GB** quads) | USGS Astropedia / NASA PDS Messenger Archive |
| **Vesta** *(Low-gravity mega-basin & equatorial troughs)* | **Dawn Framing Camera `HAMO/LAMO` DTM** (`Preusker et al. 2016`) | `60–93 m/px` (`48 ppd`) | Global (~90% illuminated) | **~400 MB** GeoTIFF | USGS Astropedia / DLR PDS Mirror |
| **Ceres** *(Cryovolcanic domes & ice-relaxed craters)* | **Dawn Framing Camera `HAMO` DTM** | `135 m/px` (`60 ppd`) | Global (`Npole`/`Spole` `127 m/px` also on S3) | **~467 MB** GeoTIFF | `asc-astropedia.s3.us-west-2.amazonaws.com` (`HTTP 206`) |
| **Venus** *(Supercritical tesserae, coronae, pancake domes)* | **Magellan `GTDR` + Stereo Radargrammetry DEM** (`Herrick et al. 2012`) | `4.6 km/px` global / `1–2 km/px` stereo | Global (`GTDR` gapfilled) / ~20% regional | **~67 MB** global gapfilled + **~1.5 GB** regional | `asc-astropedia.s3.us-west-2.amazonaws.com` (`HTTP 206`) & PDS Annex |
| **Pluto & Charon** *(Methane-ice blades, N$_2$ convection cells, canyons)* | **New Horizons `LORRI/MVIC` Encounter DEMs** (`Schenk et al. 2018`) | `300 m/px` 32-bit ISIS3 `.cub` (`90–150 m/px` stereo strips) | Encounter hemisphere (`Tartarus Dorsa`, `Sputnik Planitia`, `Charon`) | **~1.24 GB** Pluto `.cub` + **~328 MB** Charon `.cub` | `asc-astropedia.s3.us-west-2.amazonaws.com` (`HTTP 206`) |
| **Enceladus** *(Cryogenic ice-shell fractures, tiger stripes, sulci)* | **Cassini Global Stereo + SFS DEM** (`Schenk 2024`) | `200 m/px` | Global | **~130 MB** GeoTIFF | `asc-astropedia.s3.us-west-2.amazonaws.com` (`HTTP 206`) |
| **Europa, Ganymede, Io** *(Chaos rafts, double ridges, paterae)* | **Galileo Controlled DTMs** (STAC `galileo_usgs_photogrammetrically_controlled_dtms`) & `Schenk` Atlases | `20–500 m/px` regional / `1 km/px` Ganymede | `5` STAC Europa patches (e.g., `Yelland_Ridges.tif`) + PDS Annex | **~2.0 GB** combined regional patches | `astrogeo-ard` S3 (`HTTP 206`) & USGS PDS Annex / LPI |
| **Titan** *(Hydrocarbon dunes, methane river networks)* | **Cassini `RADAR` & Fluvial Mapping Archives** (`Corlies et al. 2017`) | `350 m–1 km/px` strips / `1 km/px` interpolated | Regional radar swaths (`gtdr-data.zip`, `TitanFluvialMapping`) | **~612 MB** archives on S3 (~`1.0 GB` full) | `asc-astropedia.s3.us-west-2.amazonaws.com` & NASA PDS |

### 1.2 Terrestrial Global & High-Resolution DEMs

| Dataset | Native Resolution | Vertical / Canopy Characteristics | Approx. Storage Footprint | Public Host & Format |
| :--- | :--- | :--- | :--- | :--- |
| **`ETOPO 2022`** (NOAA NCEI) | `15 arc-sec` (~`450 m/px`) & `60 arc-sec` (~`1.8 km/px`) | Combined bedrock, ice-surface, and ocean bathymetry | **~10–15 GB** (`15"`, bedrock + ice tiled NetCDF/GeoTIFF); **~900 MB** (`60"`) | `ncei.noaa.gov` / THREDDS OPeNDAP |
| **`GEBCO 2024/2025`** | `15 arc-sec` (~`450 m/px`, `43200 x 86400`) | Global land + continuous ocean bathymetry | **~4.0 GB** NetCDF / **~7.2 GB** GeoTIFF | `gebco.net` / British Oceanographic Data Centre |
| **`MERIT DEM`** (`Yamazaki et al. 2017`) | `3 arc-sec` (~`90 m/px`) | Global land (`90°N–60°S`), tree-canopy bias & stripe noise removed (used in `Goslin 2026`) | **~25 GB** compressed TAR tiles / **~47.1 GB** merged raster | U-Tokyo Hydrodynamics Lab (`hydro.iis.u-tokyo.ac.jp`) |
| **`Copernicus DEM GLO-90`** | `3 arc-sec` (~`90 m/px`) | Global Digital Surface Model (DSM); fast modern alternative/supplement to `MERIT` | **~8–10 GB** compressed COGs | AWS Open Data (`s3://copernicus-dem-90m`, `--no-sign-request`) |
| **`Copernicus DEM GLO-30 Public`** | `1 arc-sec` (~`30 m/px`, ~26,450 tiles) | Global DSM (includes canopy/buildings; used in `MESA 2025`) | **~30–35 GB** compressed COGs on S3 (**~500 GB–1.2 TB** if expanded to raw float32) | AWS Open Data (`s3://copernicus-dem-30m`, `--no-sign-request`) |
| **`FABDEM v1-2`** (`Hawker et al. 2022`) | `1 arc-sec` (~`30 m/px`) | Bare-earth `Copernicus GLO-30` with forests & buildings removed via ML (critical so fluvial models do not learn tree canopies as ridges) | **~296.7 GiB** zipped $10^\circ\times 10^\circ$ archives / **~438 GiB** COGs | Univ. of Bristol Data Repository / HuggingFace COG mirror |
| **`USGS 3DEP` (`1/3"` & `1 m`)** | `10 m/px` (`1/3"`) & `1 m/px` LiDAR | Bare-earth US topography; `Pixels2Peaks 2026` trained on **1.2 TB** curated `1 m` subset | **~150 GB** (`10 m` CONUS); **~60–100 GB** (20-biome `1 m` exemplar subset) to **1.2 TB** (full `1 m`) | AWS Open Data (`s3://prd-tnm/`, `--no-sign-request`) |

### 1.3 Co-Registered Auxiliary Conditioning Datasets (Non-Elevation)

| Auxiliary Dataset | Resolution | Variables Provided | Approx. Disk Space | Primary Role in Conditioning |
| :--- | :--- | :--- | :--- | :--- |
| **`WorldClim v2.1`** | `30 arc-sec` (~`1 km/px`) | Mean temp, temp seasonality, annual precip, precip seasonality, solar radiation (`BIO1–19`) | **~10 GB** (GeoTIFF) | Climate scalars (`Goslin 2026`, `Kanai 2024`) |
| **`ERA5-Land` Monthly** | `0.1°` (~`9–11 km/px`) | Near-surface wind vectors $(u, v)$, soil moisture, snowfall vs. melt, runoff | **~5 GB** (annual climatology subset) | Aeolian/glacial/fluvial regime indices |
| **`MERIT Hydro` / `HydroSHEDS`** | `3 arc-sec` (~`90 m/px`) | D8 flow direction, upstream drainage area $A_{\text{up}}$, river width, HAND | **~35 GB** (tiles) | River accumulation atlas (`Borg 2026`) |
| **`GLiM` + `GLHYMPS`** | Vector / `~1 km/px` raster | 16 lithological rock classes + permeability/porosity | **~2 GB** | Bedrock erodibility $K(x,y)$ & stratigraphic contrast |
| **`ESA WorldCover 10m` / `BMNG`** | `10 m` downsampled to `90–500 m` | 11 landcover classes + cloud-free seasonal albedo | **~15 GB** (`90–250 m` aggregate) | Optional texture/biome target validation |

---

## 2. Three-Tier Disk-Space Budgets

Plan storage incrementally so early Missing Middle experiments fit easily on a single workstation SSD before scaling up:

| Storage Tier | Included Datasets | Compressed Raw Storage | Processed Equal-Area Zarr/WebDataset Shards | Total Disk Budget | Recommended Use Case |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Tier 1 — Starter Multi-Body + Earth 90 m** | Moon `SLDEM2015` (22 GB) + LOLA `128 ppd` + Mars `200 m` (11 GB) + Mercury/Vesta/Ceres/Venus/Pluto/Moons (~6 GB) + Earth `MERIT 90 m` (~25 GB) + `GEBCO 2024` (4 GB) + `WorldClim`/`MERIT Hydro`/`GLiM` (~25 GB subset) | **~95 GB** | **~25–35 GB** (`float16` / `int16` predictor-2 compressed residual patches) | **~120–130 GB** | Immediate prototyping of multi-body conditioning, Laplacian residuals, and macro-to-middle reconciliation. |
| **Tier 2 — Full Meso-Scale 30 m Production** | Tier 1 + `Copernicus GLO-30` (35 GB COG) + `FABDEM v1-2 30 m` (297 GB) + curated Mars CTX/HiRISE & Lunar NAC stereo DTMs (~80 GB) | **~505 GB** | **~100–145 GB** | **~605–650 GB** | Production training across the full $10^2\text{–}10^4\text{ m}$ Missing Middle band without tree-canopy artifacts. |
| **Tier 3 — Multi-Scale + 1 m LiDAR Micro-Edge** | Tier 2 + stratified `USGS 3DEP 1 m` bare-earth LiDAR corpus (~1.2 TB, matching `Pixels2Peaks`) | **~1.7 TB** | **~300–500 GB** | **~2.0–2.2 TB** | High-resolution $1\text{–}30\text{ m}$ super-resolution and micro-scarp validation. |

---

## 3. Polite, Zero-Mobbing Acquisition & Storage Protocol

To gather multi-gigabyte planetary and Earth archives reliably **without** overwhelming NASA PDS, USGS Astropedia, or academic servers:

1. **Prefer Cloud-Native Public Mirrors First:**
   - Fetch `Copernicus GLO-90/30` and `USGS 3DEP` from **AWS Open Data S3** (`--no-sign-request`), which is engineered for global bulk distribution, rather than scraping agency portals.
   - Fetch Earth bathymetry (`ETOPO 2022` / `GEBCO 2024`) from NOAA NCEI / BODC mirrors.
   - Query USGS Astrogeology STAC (`stac.astrogeology.usgs.gov/api/`) and pull S3 planetary products (`asc-astropedia.s3.us-west-2.amazonaws.com` and `astrogeo-ard.s3-us-west-2.amazonaws.com`) strictly sequentially (avoid `planetarymaps.usgs.gov/mosaic/*` in automated scripts because it enforces `HTTP 403` on non-browser clients).
2. **Strict Single-Connection & Bandwidth Cap (`polite_dem_crawler.py`):**
   - `max_connections = 1` per host domain (zero concurrent threads per server).
   - Token-bucket rate limiter capped at **`5–10 MB/s`** (or slower on university servers like `hydro.iis.u-tokyo.ac.jp` / `uahirise.org`).
   - Randomized inter-request sleep jitter of **`3.0–8.0 s`** between tile fetches.
3. **HTTP `Range` Resume, Checksums & Polite Backoff:**
   - Stream downloads to `.part` files and resume cleanly on interruption using `Range: bytes=<offset>-`.
   - Respect `Retry-After` headers on HTTP `429` or `503` with exponential backoff (`30 s -> 60 s -> 120 s`).
   - Log `ETag`, `Content-Length`, and SHA-256 checksums in a local SQLite/JSON manifest so identical files are never fetched twice.
4. **Header-Only Pre-Filtering & Anthropogenic Purge for Tiled Earth Corpora (`GLO-30` / `FABDEM` / `3DEP`):**
   - On Cloud-Optimized GeoTIFFs (COGs), probe only the first `16 KB` (`Range: bytes=0-16383`) or inspect the companion metadata JSON/STAC index first.
   - Skip open-ocean tiles, nodata-dominated polar tiles, and redundant flat agricultural tiles before downloading pixel payloads.
   - **Anthropogenic & Vegetation Purge Filter:** Never ingest raw urban/agricultural `GLO-30` DSM pixels directly as geomorphology. Use `ESA WorldCover 10 m` classes `40` (cropland), `50` (built-up urban), `10` (dense tree cover on non-`FABDEM` rasters), plus `OpenStreetMap` road/quarry/reservoir masks (dilated by `150 m`) to **reject or mask out anthropogenic earthworks, agricultural terraces, dams, and forest canopies**. Prefer bare-earth `FABDEM v1-2` / `USGS 3DEP` tiles in barren/rock/desert/alpine/polar regimes (`WorldCover` classes `60`, `70`, `100`, plus alpine `30`).
5. **Prevent $15\times$ Disk Bloat During Storage:**
   - Never uncompress `GLO-30`, `FABDEM`, or `MERIT` into raw `float32` rasters on disk. Store training shards directly as quantized signed-sqrt `int16` or `float16` tiles compressed with `ZSTD` + horizontal differencing (`PREDICTOR=2` / Blosc shuffle in Zarr), which preserves sub-meter vertical resolution at ~`15–20%` of raw byte size.
6. **Octave-2 Sampling Balance (Anti-Atmospheric Dominance):**
   - When building `Octave 2` (`15–30 m/px`) training shards, **cap purged Earth wilderness tiles to match the combined sample count of airless Lunar (`Kaguya TC v2 7–10 m`, `SLDEM 59 m`, `LOLA Polar 10–30 m`, `LROC NAC`) and dry Martian (`MRO CTX 18–20 m`, `HiRISE 1–2 m`) shards** (`~1 : 1 : 1` terrestrial wilderness : dry Martian : airless Lunar) so terrestrial atmospheric erosion cannot drown out Lunar mare-vs-megaregolith or Martian aeolian signatures at high frequencies.
