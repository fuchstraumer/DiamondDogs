# Action Items, Literature Extraction & Research Roadmap (`AlienPlanets`)

*Created 2026-11-13. Unites the prior diffusion/exotic-terrain analysis ([`PlanetLab/notes/diffusion-literature.md`](file:///C:/SoftwareDev/DiamondDogs/applications/PlanetLab/notes/diffusion-literature.md)) with the DEM acquisition survey, multi-body conditioning specification, and `DocParse` expansion (`DOC-86` to `DOC-89`).*

---

## 1. Track A — Literature & Equations to Extract (`DocParse` Library)

All 22 diffusion, spatial-style, and synthetic-landform papers now live in `C:\SoftwareDev\DocParse\inputs\` with strict ASD-STE100 Markdown summaries in `C:\SoftwareDev\DocParse\results\`. Key extraction targets by technique:

### 1.1 Existing 18 Diffusion & Spatial-Style Papers (`DOC-14`, `DOC-28`, `DOC-59` to `DOC-74`)
| Paper (`DocParse` MD) | Core Technique / Equation to Adopt | `AlienPlanets` Target Module |
| :--- | :--- | :--- |
| [`Goslin2026_InfiniteDiffusion_TerrainGeneration.md`](file:///C:/SoftwareDev/DocParse/results/Goslin2026_InfiniteDiffusion_TerrainGeneration.md) | Signed-sqrt transform $f(z) = \operatorname{sign}(z)\sqrt{\|z\|}$, Laplacian base/residual drift re-extraction, `InfiniteDiffusion` lazy LRU windowing, 1–2 step sCM consistency distillation | Core band-pass architecture & streaming inference |
| [`Jain2026_Pixels2Peaks_TerrainDiffusion.md`](file:///C:/SoftwareDev/DocParse/results/Jain2026_Pixels2Peaks_TerrainDiffusion.md) | In-loop GPU pointer-jumping `FastFlow` breaching guidance ($\mathcal{L}_{\text{hyd}}$), slope/curvature moment guidance ($\mathcal{L}_{\text{geo}}$), low-$t_0$ SDEdit polishing, 2D `SpotDiffusion` shifts | Hydrological guardrail (gated by $I_{\text{fluv}}$) & SDEdit phase-lock |
| [`Borg2026_TerrestrialPlanetsDiffusion.md`](file:///C:/SoftwareDev/DocParse/results/Borg2026_TerrestrialPlanetsDiffusion.md) | Quadsphere equal-area tiling, direct channel concatenation vs. ControlNet (`+40%` speed, `-24%` VRAM), `CFG = 3.0` on upstream river atlas, irregular simplex-eroded masks, synthetic data augmentation proposal (Sec. 8) | Planetary projection & river-network CFG |
| [`Lochner2023_InteractiveTerrainDiffusion.md`](file:///C:/SoftwareDev/DocParse/results/Lochner2023_InteractiveTerrainDiffusion.md) | 48-D style vector $\boldsymbol{\tau} = [H_{\text{slope}}, H_{z_{\text{norm}}}, H_{S_I}]$ injected via U-Net cross-attention; **sampled from non-overlapping same-regime exemplars** to prevent target shortcut leakage | Regional biome style conditioning ($\boldsymbol{\tau}_{\text{nbr}}$, $40\text{–}50\%$ dropout) |
| [`Argudo2025_TerrainDescriptors.md`](file:///C:/SoftwareDev/DocParse/results/Argudo2025_TerrainDescriptors.md) | Fast $O(N)$ GPU operators for principal curvatures $(k_1, k_2)$, shape index $S_I$, openness $\phi_L$, TPI, geomorphons, and TWI; **adapted with shared physical Nyquist low-pass floor + fixed-meter Gaussian derivative kernels** | Resolution-invariant $S_I(\sigma_{\text{phys}})$, middle-to-micro noise steering & evaluation |
| [`Perche2023_SpatialisedStyleTerrain.md`](file:///C:/SoftwareDev/DocParse/results/Perche2023_SpatialisedStyleTerrain.md) | Dual-latent $W^+ \times F$ decoupling coarse spatial layout $f$ from fine-scale style $w_k$ (fast $16\times$ GAN alternative or cross-scale transfer testbed) | Rapid style-transfer baseline & alien macro + Earth micro hybrids |
| [`Perche2025_VectorBasedTerrainModelling.md`](file:///C:/SoftwareDev/DocParse/results/Perche2025_VectorBasedTerrainModelling.md) | Compactly supported anisotropic Gaussian/ellipsoidal primitives along vector skeletons | Procedural generation of directional alien landforms (Europa double ridges, Pluto ice blades, coronae) |
| [`Khanna2024_DiffusionSat_FoundationModel.md`](file:///C:/SoftwareDev/DocParse/results/Khanna2024_DiffusionSat_FoundationModel.md) | Continuous numerical metadata embedding alongside diffusion timestep embedding | Injection mechanism for $\mathbf{c}_{\text{regime}} \in \mathbb{R}^{12}$ |
| [`Sun2025_LDDEM_PlanetaryLatentDiffusion.md`](file:///C:/SoftwareDev/DocParse/results/Sun2025_LDDEM_PlanetaryLatentDiffusion.md) | Documents Lunar/Martian 463 m/px training pitfalls: flat-plain noise over-interpretation and high-albedo/icy generalization degradation | Motivates flat-plain noise gate $\psi_{\text{flat}}(S)$ & elevation-native (non-RGB) conditioning |
| [`BornePons2025_MESA_TextDrivenTerrainDiffusion.md`](file:///C:/SoftwareDev/DocParse/results/BornePons2025_MESA_TextDrivenTerrainDiffusion.md) & [`Higo2025_TerraFusion_LatentDiffusionTerrain.md`](file:///C:/SoftwareDev/DocParse/results/Higo2025_TerraFusion_LatentDiffusionTerrain.md) | Masked $v$-prediction for data voids/clouds; **shared-backbone dual-head joint geometry + surface appearance/state synthesis** | Void-mask loss for partial planetary DEMs & multi-channel $\mathbf{Y}_{\text{meso}}$ physical state output head |
| [`Davis2026_PlateLocalRiverGeneration.md`](file:///C:/SoftwareDev/DocParse/results/Davis2026_PlateLocalRiverGeneration.md), [`Frolov2025_SpotDiffusion_SeamlessTiling.md`](file:///C:/SoftwareDev/DocParse/results/Frolov2025_SpotDiffusion_SeamlessTiling.md), [`Aversa2023_DiffInfinite_RandomPatchDiffusion.md`](file:///C:/SoftwareDev/DocParse/results/Aversa2023_DiffInfinite_RandomPatchDiffusion.md), [`Madar2025_TiledDiffusion.md`](file:///C:/SoftwareDev/DocParse/results/Madar2025_TiledDiffusion.md) | Lazy Voronoi plate rivers; zero-overlap shifted tiling; random-patch diffusion; boundary-aware tiling | Tiling ablations and lazy river fallback |

### 1.2 Four Newly Ingested `AlienPlanets` Gap Papers (`DOC-86` to `DOC-89`)
| Paper (`DocParse` MD) | Core Technique / Equation to Adopt | `AlienPlanets` Target Module |
| :--- | :--- | :--- |
| [`Yang2025_Arenite_SandstoneSimulator.md`](file:///C:/SoftwareDev/DocParse/results/Yang2025_Arenite_SandstoneSimulator.md) (`DOC-86`) | Stress-erosion MPM feedback loop for stratified sandstone arches, hoodoos, alcoves, and buttes | Synthetic alien landform training data generator & $d_{\text{weather}}$ supervision |
| [`Maesumi2024_OneNoiseToRuleThemAll.md`](file:///C:/SoftwareDev/DocParse/results/Maesumi2024_OneNoiseToRuleThemAll.md) (`DOC-87`) | Spatially-varying CutMix conditioning during diffusion training & inverse procedural material parameter optimization | Spatial regime-blending augmentation & physical-to-material embedding bridge |
| [`Kanai2024_SeasonalTerrainKoppenConditioning.md`](file:///C:/SoftwareDev/DocParse/results/Kanai2024_SeasonalTerrainKoppenConditioning.md) (`DOC-88`) | Köppen Periodic Conditioning ($\mathcal{S}_m$ permutation), orographic lapse rate (Eq. 13), and KPD modulation interpolation ($\beta', \gamma'$) | Orbital-phase conditioning & continuous seasonal frost/wetness/albedo synthesis |
| [`Moores2017_PlutoBladedTerrainPenitentes.md`](file:///C:/SoftwareDev/DocParse/results/Moores2017_PlutoBladedTerrainPenitentes.md) (`DOC-89`) | Coupled radiative-sublimation instability forming directional kilometer-scale methane-ice blades on Pluto | Synthetic cryogenic bladed-terrain generator & $I_{\text{sub}}$ / $s_{\text{vol}}$ regime physics |

### 1.3 Candidate Follow-Up Papers for Future `DocParse` Ingestion
- **Planetary DEM Calibration Papers:** `Barker et al. (2016)` (*Icarus* 273, `SLDEM2015` error budget), `Fergason et al. (2018)` (Mars 200 m blended DEM), `Schenk et al. (2018)` (*Icarus* 314, Pluto & Charon global topography), `Hawker et al. (2022)` (`FABDEM` bare-earth ML canopy removal), `Corlies et al. (2017)` (Titan global topography).
- **Multi-Scale & LOD Terrain Diffusion:** `Jain, Sharma & Rajan (3DV 2024)` (*Learning Based Infinite Terrain Generation with Level of Detailing*) and `Guerin et al. (2022)` ([`Guerin2022_GradientTerrainAuthoring.md`](file:///C:/SoftwareDev/DocParse/results/Guerin2022_GradientTerrainAuthoring.md), already in `DocParse`).

---

## 2. Track B — Polite Webcrawls & Catalog Indexing Tasks

Run these **in order**, strictly single-connection and rate-limited via [`scripts/polite_dem_crawler.py`](file:///C:/SoftwareDev/DiamondDogs/applications/AlienPlanets/scripts/polite_dem_crawler.py):

1. **Crawl 1 — USGS Astropedia S3 & STAC Planetary Pull (~5–25 GB Tier-1 Starter):**
   - Run `verify-headers --tier planetary-compact` against verified AWS S3 endpoints (`asc-astropedia.s3.us-west-2.amazonaws.com` and `astrogeo-ard.s3-us-west-2.amazonaws.com`) rather than `planetarymaps.usgs.gov/mosaic/` (which blocks automated non-browser clients with `HTTP 403`).
   - Paginate `https://stac.astrogeology.usgs.gov/api/collections/` with `3 s` polite delays to index stratified regional tiles from `kaguya_terrain_camera_usgs_dtms_v2_equi` (`118,379` items) and `mro_ctx_controlled_usgs_dtms` (`44,628` items), then pull the ~`5 GB` global compact suite (LOLA polar `30 m`, Ceres `60 ppd`, Enceladus `200 m`, Venus `4.6 km`, Pluto & Charon `300 m` `.cub`, Europa Galileo DTMs) at `<= 8 MB/s`.
2. **Crawl 2 — AWS Open Data Earth S3 Bucket Index & COG Header Scan (`0 GB` pixel waste):**
   - Run `aws s3 ls --no-sign-request --recursive s3://copernicus-dem-90m/` and `s3://copernicus-dem-30m/` to save the complete ~26,450-tile catalog list locally.
   - Fetch only the first `16 KB` (`Range: bytes=0-16383`) or companion GeoJSON metadata of candidate tiles to score elevation variance, relief, and land fraction into a local SQLite index before downloading `GLO-90` (~`8–10 GB`) or stratified `GLO-30` / `FABDEM` subsets.
3. **Crawl 3 — Global Bathymetry & Conditioning Rasters (~45–60 GB):**
   - Pull `GEBCO 2024` (`4 GB` NetCDF), `WorldClim v2.1` bioclimatic GeoTIFFs (`~10 GB`), `GLiM` lithology + `GLHYMPS` (`~2 GB`), and `MERIT DEM 90 m` + `MERIT Hydro` (`~25–35 GB` compressed TARs, respecting polite delays on `hydro.iis.u-tokyo.ac.jp`).
4. **Crawl 4 — Targeted Exotic & High-Resolution Planetary DTM Index (`~1–5 GB` initial):**
   - Query the USGS Astrogeology STAC API (`stac.astrogeology.usgs.gov/api/collections`, including `mro_hirise_socet_dtms` and `galileo_usgs_photogrammetrically_controlled_dtms`) and crawl static HTML index pages (with `3–5 s` delay) of:
     - **USGS PDS Annex** (`asc-astropedia.s3.us-west-2.amazonaws.com` `Titan/Cassini/`, `Io/`, plus LPI Planetary Atlases) for Cassini `Titan`, `Io`, and Magellan `Venus` regional stereo DEMs,
     - **MRO HiRISE DTM catalog** (`uahirise.org/dtm/`) filtered by landform keywords (`dune`, `gully`, `chaos`, `crater`, `fan`, `layered`),
     - **LROC NAC DTM catalog** (`lroc.sese.asu.edu`) filtered by crater morphology (simple, complex central-peak, wrinkle ridge, sinuous rille).

---

## 3. Track C — Techniques & Prototypes to Build (Phased Engineering Milestones)

### Phase 1 — Zero-Training Frequency-Split & Scale-Normalized Descriptor Testbed (Immediate, CPU/Single-GPU)
- **Objective:** Validate both frequency-band seams and resolution invariance across multi-body DEMs without training a single neural weight.
- **Work:**
  1. Write a Python/NumPy/PyTorch prototype implementing the signed-sqrt transform (`Goslin 2026`), $8\times$ Gaussian Laplacian pyramid split, and exact orthogonal drift projection $H_{\text{mid}}^{\perp} = \hat{H}_{\text{mid}} - \mathcal{P}_{\text{low}}(\hat{H}_{\text{mid}})$.
  2. Test swapping $H_{\text{mid}}^{\perp}$ between two different tiles (e.g., grafting real Martian/Lunar/Earth meso residuals onto a synthetic `PlanetLab` smooth tectonic shelf) to measure mass/volume conservation error and edge continuity.
  3. Replace naive $3 \times 3$ quadratic finite differences with the **Shared Physical Nyquist Low-Pass Floor** ($\lambda_{\text{floor}} = 2\,\Delta x_{\text{ref}}$) and **Lindeberg Scale-Normalized Gaussian Derivative Kernels** $\mathcal{H}_{ij}(\mathbf{x}; \sigma_{\text{phys}}) = \sigma_{\text{phys}}^2 (\partial_{ij} G_{\sigma_{\text{phys}}} * Z_{\text{floor}})$ evaluated at fixed ground distances $\sigma_{\text{phys}} \in \{250\text{ m}, 500\text{ m}, 1000\text{ m}\}$. Verify on `30 m` Earth vs. `200 m` Mars/Lunar tiles that $S_I(\sigma_{\text{phys}})$ histograms remain invariant to native pixel spacing $\Delta x_{\text{body}}$ and free of sensor-resolution leakage.
  4. Prototype the GPU 6-family descriptor pass (`Argudo 2025`: $S, \theta_{\text{iso}}, k_1(\sigma_{\text{phys}}), k_2(\sigma_{\text{phys}}), S_I(\sigma_{\text{phys}}), \phi_L$) and verify the flat-plain noise suppression gate $\psi_{\text{flat}}(S)$ on lunar mare and desert playa test patches.

### Phase 2 — Equal-Area Multi-Body Patch Slicer, Disjoint Exemplar Pairer & Physical State Extractor
- **Objective:** Build the unified dataset preprocessor producing aligned training shards across Earth, Moon, Mars, Mercury, Vesta, Ceres, and Pluto without Layer-C target checksum leakage.
- **Work:**
  1. Reproject spherical GeoTIFFs onto **latitude-stretched equal-area $2048\times 2048$ windows** (`Goslin 2026` Appendix F) or **quadsphere cube faces** (`Borg 2026` Sec. 6.1) so pixel area $\Delta x^2$ is uniform from equator to mid-latitudes, then pre-filter all DEMs to the shared Nyquist floor $\lambda_{\text{floor}}$ before descriptor extraction.
  2. Implement **Non-Overlapping Same-Regime Exemplar Pairing (`Lochner 2023` StyleDEM Protocol):** extract $\boldsymbol{\tau}_{\text{nbr}} \in \mathbb{R}^{48}$ only from a spatially disjoint patch ($\|\mathbf{x}_i - \mathbf{x}_j\| > 2\,W_{\text{patch}}$) in the same $(\mathbf{c}_{\text{regime}}, \Delta L_{\text{macro}})$ cluster — never from the target tile itself.
  3. Compute the 5 deterministic auxiliary physical state supervision targets $[h_{\text{sed}}, d_{\text{weather}}, \phi_{\text{clast}}, w_{\text{moist}}, s_{\text{vol}}]$ per tile alongside `[H_mid_gt, valid_mask]`, `[L_mean, L_p05, Q_river, TWI, K_lith, h_strat, O_xx, O_xy]`, and continuous vector $\mathbf{c}_{\text{regime}} \in \mathbb{R}^{12}$.
  4. Store in `ZSTD` + Predictor-2 compressed Zarr or WebDataset `.tar` shards (`float16` / quantized `int16`).

### Phase 3 — Synthetic Alien Landform Bootstrapping
- **Objective:** Populate missing planetary regimes (`Europa`, `Io`, `Pluto`, extreme layered sandstone/karst) with physically grounded synthetic patches (with exact known physical state channels $\mathbf{Y}_{\text{meso}}$).
- **Generators to Build:**
  1. **Gravity-Scaled Impact Bombardment:** Poisson-disk power-law craters ($N(>D) \propto D^{-2}$) transitioning from simple bowls ($d/D \approx 0.2$) to complex flat-floored central-peak terraced craters above $D_{\text{tr}} \propto g^{-1}$, plus ballistic ejecta rays, regolith blanketing $h_{\text{sed}}$, and viscous crater relaxation (`I_visco`).
  2. **Sublimation Penitentes (`Moores 2017`):** Simplified 2D radiative-reflection + solar-zenith sublimation solver generating oriented methane-ice blade fields (`I_sub`, `O_xx`, `O_xy`, $s_{\text{vol}}$).
  3. **Cryo-Shell Chaos & Cycloidal Double Ridges (`Perche 2025`):** Voronoi fractured crustal rafts rotated/tilted in a slush matrix plus cycloidal vector-skeleton ridge extrusions.
  4. **Stratified Sandstone / Differential Erosion (`Yang 2025 Arenite` / `Perne 2017`):** Pre-baked MPM/stream-power layered heightfield exemplars for extreme hoodoos and mesas with exact damage/weathering index $d_{\text{weather}}$.

### Phase 4 — Multi-Channel Missing-Middle Diffusion Training, Asymmetric CFG & Consistency Distillation
- **Objective:** Train and benchmark the unified multi-body meso-scale generator outputting geometry + physical state channels without conditioning shortcut collapse.
- **Architecture & Ablations:**
  1. **Backbone & Dual Head (`MESA` / `TerraFusion` Adaptation):** `EDM2` U-Net (`Goslin 2026` Table 5) with shared central blocks predicting the 6-channel tensor $\mathbf{Y}_{\text{meso}} = [H_{\text{mid}}^{\perp}, h_{\text{sed}}, d_{\text{weather}}, \phi_{\text{clast}}, w_{\text{moist}}, s_{\text{vol}}]$, conditioned via concatenated $\mathbf{C}_{\text{spatial}}$, `DiffusionSat`-style projected $\mathbf{c}_{\text{regime}}$, and cross-attention $\boldsymbol{\tau}_{\text{nbr}}$.
  2. **Loss:** Masked $v$-prediction (`MESA 2025` Eq. 6) so partial planetary DEMs (Venus/Galileo/Titan) and unobserved surface-state masks train cleanly alongside complete tiles without edge artifacts.
  3. **Asymmetric Factorized CFG & CutMix:** Drop $\mathbf{C}_{\text{spatial}}$ at $p_A = 0.05\text{–}0.10$, $\mathbf{c}_{\text{regime}}$ at $p_B = 0.15$, and neighbor-sampled $\boldsymbol{\tau}_{\text{nbr}}$ independently at **$p_C = 0.40\text{–}0.50$**, paired with `Maesumi 2024` spatial CutMix across regimes. Verify ablation showing Layers A + B alone generate valid geomorphology even when $\boldsymbol{\tau} = \varnothing$.
  4. **Inference Guardrails:** Add Wasserstein-1 macro-relief compatibility projection on artist presets $\boldsymbol{\tau}_{\text{artist}}$ (preventing flat-plain micro-ripple contradictions), regime-gated `FastFlow` guidance ($\lambda_{\text{hyd}} \propto I_{\text{fluv}}$, `Pixels2Peaks`), and `InfiniteDiffusion` 1–2 step sCM consistency distillation (`0.63 s/tile` target latency for interactive `DiamondDogs` streaming).

### Phase 5 — Quixel Megascans (`DINOv2`) Catalog-Key Bridge, Seasonal KPD Modulation & `NoiseGraph` Coupling
- **Objective:** Unify distant-to-near terrain texturing, seasonal frost/wetness cycles, 3D rock scattering, and high-frequency procedural noise around a shared physical-semantic lookup contract.
- **Work:**
  1. **Offline Megascans `DINOv2` + Parameter Indexer:** Render all Quixel Megascans 3D rock meshes and material height/normal/cavity sets under unlit multi-azimuth matcap/normal views, extract PCA-whitened `DINOv2` (`ViT-L/14`) structural vectors $\hat{\mathbf{e}}_{\text{DINOv2}}(a) \in \mathbb{R}^{64}$, and combine with geological ($\mathbf{p}_{\text{geo}}$), physical compatibility ($\mathbf{p}_{\text{phys}}$), and CIELAB mineral color ($\mathbf{p}_{\text{color}}$) sub-keys into a compact $\mathbf{k}_a \in \mathbb{R}^{128}$ GPU-resident asset catalog index.
  2. **Physical-State-to-`DINOv2` Adapter & Shader Query:** Train a lightweight adapter $\psi_{\text{proj}}$ mapping `[K_lith, h_strat, S_I(sigma_phys), C(sigma_phys), d_weather]` into $\mathbb{R}^{64}$ (`Maesumi 2024`-style spherical embedding) so any terrain texel queries top-$K$ Megascans materials at distant/mid views before `<10 m` micro-noise resolves.
  3. **Seasonal Orbital-Phase Modulation (`Kanai 2024` KPD):** Integrate cyclically permuted annual climate rasters ($\mathcal{S}_m$), orographic lapse rate $\Gamma_{\text{body}}$, and interpolated KPD tensors $(\beta', \gamma')$ to animate continuous snowline, volatile frost ($s_{\text{vol}}$), wetness ($w_{\text{moist}}$), and mineral albedo transitions without hemisphere bias.
  4. **`NoiseGraph` (`IOctaveRule`) & 3D Scatter Wiring:** Feed the same $\mathbf{Y}_{\text{meso}}$ channels $(h_{\text{sed}}, d_{\text{weather}}, \phi_{\text{clast}})$ and matched Megascans $\mathbf{p}_{\text{geo}}$ keys into Slang micro-noise shaders and instanced 3D rock scatter placement so close-range rocks and micro-relief share identical fracture habit and mineralogy with distant terrain textures.
