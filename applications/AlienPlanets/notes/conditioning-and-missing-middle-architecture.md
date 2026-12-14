# Multi-Body Conditioning & Reconciling the "Missing Middle" Frequency Band

*Created 2026-11-13 for `applications/AlienPlanets`. Synthesizes conditioning and scale-separation mechanisms from [`Goslin2026`](file:///C:/SoftwareDev/DocParse/results/Goslin2026_InfiniteDiffusion_TerrainGeneration.md), [`Borg2026`](file:///C:/SoftwareDev/DocParse/results/Borg2026_TerrestrialPlanetsDiffusion.md), [`Jain2026`](file:///C:/SoftwareDev/DocParse/results/Jain2026_Pixels2Peaks_TerrainDiffusion.md), [`Lochner2023`](file:///C:/SoftwareDev/DocParse/results/Lochner2023_InteractiveTerrainDiffusion.md), [`Argudo2025`](file:///C:/SoftwareDev/DocParse/results/Argudo2025_TerrainDescriptors.md), [`Khanna2024`](file:///C:/SoftwareDev/DocParse/results/Khanna2024_DiffusionSat_FoundationModel.md), [`Sun2025`](file:///C:/SoftwareDev/DocParse/results/Sun2025_LDDEM_PlanetaryLatentDiffusion.md), [`Maesumi2024`](file:///C:/SoftwareDev/DocParse/results/Maesumi2024_OneNoiseToRuleThemAll.md), [`Kanai2024`](file:///C:/SoftwareDev/DocParse/results/Kanai2024_SeasonalTerrainKoppenConditioning.md), [`Yang2025`](file:///C:/SoftwareDev/DocParse/results/Yang2025_Arenite_SandstoneSimulator.md), and [`Moores2017`](file:///C:/SoftwareDev/DocParse/results/Moores2017_PlutoBladedTerrainPenitentes.md).*

---

## 1. Beyond Raw Elevation: Labeling & Conditioning for Multi-Body Control

### 1.1 Why Discrete Body/Biome Labels Fail
Training a diffusion model with discrete planet tags (`"Earth"`, `"Mars"`, `"Moon"`) or incompatible class palettes (`"Snow/Ice"` at $+28.8^\circ\text{C}$) produces **prior collapse**:
- `Borg et al. (2026)` (Fig. 3) show that incompatible conditioning tags are ignored in favor of dominant training correlations.
- `Sun et al. (2025)` (*LD-DEM*, Section 4.2 & Section 5) show that RGB-to-DEM models over-interpret albedo noise on flat mare plains and fail when surface albedo shifts from dark silicate regolith to bright ice.
- Discrete class names also create sharp step discontinuities when requesting transitional worlds (e.g., a semi-arid early Mars with patchy paleo-rivers and heavy cratering).

**Core Principle:** Replace planet names and text prompts with **physics-grounded, dimensionless continuous conditioning** computed identically from both training DEM corpora and `PlanetLab`'s runtime physics outputs.

### 1.2 Three-Layer Conditioning Specification

#### Layer A — Coarse Spatial Conditioning Tensor $\mathbf{C}_{\text{spatial}}(x, y)$
Concatenated directly into the denoiser U-Net input (`Borg 2026` Table 3 shows direct input concatenation is **26–40% faster** and uses **24% less VRAM** than ControlNet):

1. **Coarse Base Elevation Statistics (`Goslin 2026` Sec. 5.3):**
   - `L_mean(x, y)` and `L_p05(x, y)` computed in signed square-root space $\tilde{z} = \operatorname{sign}(z)\sqrt{|z|}$ (`Goslin 2026` Appendix G) at macro scale ($\Delta x \approx 10\text{–}23\text{ km}$). Storing the 5th percentile alongside the mean distinguishes deep incised plateaus/canyons from smooth plains at the same mean altitude.
2. **Hydrological Discharge & Wetness Atlas (`Borg 2026` Sec. 5, `Argudo 2025`):**
   - `Q_river(x, y) = log(1 + P(x,y) * A_upstream(x,y))` (derived from `MERIT Hydro` on Earth, valley-network drainage routing on Mars/Titan, and **`0` everywhere** on airless or non-fluvial worlds).
   - `TWI(x, y) = ln(A_upstream / max(eps, tan S))` encoding valley floor saturation vs. ridge crest dryness.
3. **Lithology, Erodibility & Stratigraphy (`Perne 2017`, `Cordonnier 2018`, `Braun 2025`):**
   - `K_lith(x, y)`: dimensionless bedrock erodibility / compressive strength (`GLiM` + `GLHYMPS` on Earth; mare basalt vs. highland megaregolith on Moon/Mercury; soft sulfate/aeolian deposits vs. basalt caps on Mars).
   - `h_strat(x, y)`: bedding/caprock stratification contrast driving stepped mesas and duricrust benches (`0` on homogeneous shields/regolith).
4. **Anisotropic Structure Orientation Tensor (`Cortial 2019`, `Hergarten & Robl 2022`, `Moores 2017`):**
   - `O_xx = cos(2 * theta)`, `O_xy = sin(2 * theta)` (double-angle representation avoiding $0^\circ / 180^\circ$ wraparound).
   - Encodes tectonic fold/thrust strike (Earth/Venus tesserae), prevailing wind azimuth (dunes/yardangs on Earth/Mars/Titan), or solar insolation strike (sublimation blades on Pluto).

#### Layer B — Continuous Dimensionless Physical Regime Vector $\mathbf{c}_{\text{regime}} \in \mathbb{R}^{12}$
Injected alongside the diffusion noise embedding using `DiffusionSat` (`Khanna 2024`) / `Goslin (2026)` magnitude-preserving Fourier/linear projections:

| Index | Dimensionless Scalar | Physical Definition / Proxy | Earth Humid | Earth Arid | Mars Paleo/Modern | Moon / Mercury | Pluto (`Tartarus`) | Europa (`Chaos`) |
| :---: | :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| 1 | $\tilde{g}$ | $\log_{10}(g / g_{\oplus})$ (controls repose angle & crater $D_{\text{tr}} \propto g^{-1}$) | $0.0$ | $0.0$ | $-0.42$ | $-0.78$ / $-0.42$ | $-1.20$ | $-0.87$ |
| 2 | $I_{\text{fluv}}$ | $\max(0, P - E) / P_0$ (runoff incision intensity; gates `FastFlow`) | $0.6\text{–}1.0$ | $0.0\text{–}0.15$ | $0.0\text{–}0.25$ | $0.0$ | $0.0$ | $0.0$ |
| 3 | $I_{\text{aeol}}$ | $\rho_{\text{atm}} u_*^3 / (\rho_{\text{grain}} g \Phi_0)$ (aeolian dune/yardang mobility) | $0.05$ | $0.7\text{–}1.0$ | $0.5\text{–}0.9$ | $0.0$ | $0.05$ | $0.0$ |
| 4 | $I_{\text{glac}}$ | Normalized ice flux above Equilibrium Line Altitude (`Liebl 2023`) | $0.0\text{–}0.9$ | $0.0$ | $0.1\text{–}0.4$ (polar) | $0.0$ | $0.3$ (N$_2$ glacier) | $0.0$ |
| 5 | $I_{\text{crater}}$ | Impact crater saturation density / surface age proxy $\in [0,1]$ | $0.01$ | $0.02$ | $0.3\text{–}0.85$ | $0.7\text{–}1.0$ | $0.2\text{–}0.6$ | $0.05$ |
| 6 | $I_{\text{sub}}$ | Solar-radiative sublimation / penitente instability (`Moores 2017`) | $0.0$ | $0.0$ | $0.1$ (south polar) | $0.0$ | $0.85\text{–}1.0$ | $0.2$ |
| 7 | $I_{\text{volc}}$ | Shield / caldera / flood-basalt resurfacing fraction $\in [0, 1]$ | $0.05$ | $0.05$ | $0.4\text{–}0.8$ | $0.2\text{–}0.9$ (mare) | $0.1$ | $0.2$ (cryo) |
| 8 | $I_{\text{visco}}$ | Ductile / diapiric ice-shell or lower-crust relaxation $\in [0, 1]$ | $0.05$ | $0.05$ | $0.1$ | $0.0$ | $0.6$ | $0.9\text{–}1.0$ |
| 9–10 | $(T_{\text{mean}}, \Delta T_{\text{seas}})$ | Surface temperature + seasonal amplitude (`Goslin 2026`, `Kanai 2024`) | real | real | real | noise-masked | real | real |
| 11–12 | $(\cos \psi_{\text{insol}}, \sin \psi_{\text{insol}})$ | Periodic Köppen / insolation phase (`Kanai 2024` Sec. 3.2) | periodic | periodic | periodic | $0$ | periodic | $0$ |

*Note on Missing Observations (`Goslin 2026` Sec. 5.3):* When a variable is physically absent or unmeasured (e.g., atmospheric climate on airless Moon/Mercury, or ocean bathymetry temperatures), set the physical active mask to `0` and fill unmeasured climate channels with standard Gaussian noise during training so the network learns to ignore inactive modalities cleanly.

#### Layer C — Resolution-Invariant Geomorphological Style Signature $\boldsymbol{\tau} \in \mathbb{R}^{48}$ (`Lochner 2023`, `Argudo 2025`)
Injected via U-Net cross-attention tokens (`Lochner et al. 2023` Eq. 11) as a **regional stylistic steering prior** (never extracted from the target ground-truth patch itself during training):
- `16`-bin histogram of physical-scale slope angle $S(\sigma_{\text{phys}}) = \arctan\|\nabla (G_{\sigma_{\text{phys}}} * Z_{\text{floor}})\|$,
- `16`-bin histogram of normalized relative elevation (hypsometric distribution separating flat-topped mesas/mare plains from sharp Alpine peaks),
- `16`-bin histogram of scale-normalized shape index $S_I(\sigma_{\text{phys}}) = \frac{2}{\pi}\arctan\frac{k_1(\sigma_{\text{phys}}) + k_2(\sigma_{\text{phys}})}{k_1(\sigma_{\text{phys}}) - k_2(\sigma_{\text{phys}})}$ (`Argudo 2025` Eq. 5, separating bowls/craters $S_I \approx -1$ from ridges/domes $S_I \approx +1$).

##### Guardrail C.1 — Preventing Sensor-Resolution Leakage in Principal Curvatures $(k_1, k_2)$ (Descriptor Only — Never Discarding Training Target Detail)
Although Koenderink's shape index $S_I$ is algebraically dimensionless, principal curvatures $(k_1, k_2)$ are second spatial derivatives. Evaluating Eq. (1) of `Argudo et al. (2025)` with a raw $3 \times 3$ pixel stencil across heterogeneous orbital DEMs (`30 m` Earth `GLO-30` vs. `59 m` Lunar `SLDEM` vs. `200 m` Mars `MOLA/HRSC` vs. `300 m` Pluto vs. `665 m` Mercury) encodes the **sensor noise floor and native grid spacing $\Delta x_{\text{body}}$** directly into $[k_1, k_2]$, creating a backdoor planetary tag (`Argudo 2025` Sec. 4.3 explicitly notes that single-pixel sensor noise corrupts raw quadratic curvature stencils).

*Crucial Scope Distinction:* The Nyquist low-pass floor below applies **strictly to computing the 48-D conditioning signature $\boldsymbol{\tau}$** (so cross-body style histograms compare identical physical scales). It does **not** downsample or throw away high-resolution Lunar (`SLDEM`/`Kaguya`/`LROC`), Martian (`CTX`/`HiRISE`), or Earth (`FABDEM`/`3DEP`) pixels from the generative diffusion targets — those full-resolution pixels are preserved in **Octave 2 (`15–30 m/px`)** via the Two-Octave Laplacian Pyramid + Fourier Nyquist Loss Masking architecture in **Section 2.1**.

Eliminate grid-resolution leakage in $\boldsymbol{\tau}$ via a two-stage physical-space operator:
1. **Shared Physical Nyquist Low-Pass Floor ($\lambda_{\text{floor}} = 2\,\Delta x_{\text{ref}}$):**
   Before computing any training or exemplar descriptor across multi-body corpora, low-pass filter every DEM with native pixel spacing $\Delta x_{\text{body}} < \Delta x_{\text{ref}}$ (where $\Delta x_{\text{ref}}$ is the shared reference grid spacing of the meso band, e.g., $\Delta x_{\text{ref}} = 200\text{ m}$ for global planetary synthesis or $90\text{ m}$ for the inner-solar-system tier) using an anti-aliasing Gaussian kernel with pixel standard deviation:
   $$\sigma_{\text{floor,px}}(\Delta x_{\text{body}}) = \frac{1}{2}\frac{\sqrt{\max\!\left(0, \, \Delta x_{\text{ref}}^2 - \Delta x_{\text{body}}^2\right)}}{\Delta x_{\text{body}}}, \qquad Z_{\text{floor}} = G_{\sigma_{\text{floor,px}}} * Z$$
   This equalizes the upper spatial frequency cutoff to $k_{\text{Nyq,shared}} = \frac{\pi}{\Delta x_{\text{ref}}}$ across all bodies so `30 m` Earth DEMs cannot exhibit higher micro-curvature energy than `200 m` Mars or Lunar DEMs.
2. **Scale-Normalized Gaussian Derivative Kernels at Fixed Physical Ground Distances:**
   Never use $3 \times 3$ finite differences. Instead, evaluate the Lindeberg scale-normalized physical Hessian $\mathcal{H}_{ij}(\mathbf{x}; \sigma_{\text{phys}})$ at fixed physical ground distances $\sigma_{\text{phys}} \in \{250\text{ m}, 500\text{ m}, 1000\text{ m}\}$ (converted to pixel radius $\sigma_{\text{px}} = \sigma_{\text{phys}} / \Delta x_{\text{body}}$):
   $$\mathcal{H}_{ij}(\mathbf{x}; \sigma_{\text{phys}}) = \sigma_{\text{phys}}^2 \left(\frac{\partial^2 G_{\sigma_{\text{phys}}}}{\partial x_i \partial x_j} * Z_{\text{floor}}\right)\!(\mathbf{x}), \qquad i, j \in \{x, y\}$$
   Extract eigenvalues $\left(k_1(\sigma_{\text{phys}}), \, k_2(\sigma_{\text{phys}})\right)$ and curvedness $C(\sigma_{\text{phys}}) = \sqrt{\left(k_1^2 + k_2^2\right)/2}$ from $\mathcal{H}_{ij}(\mathbf{x}; \sigma_{\text{phys}})$, and weight or gate the $S_I(\sigma_{\text{phys}})$ histogram accumulation by $\operatorname{smoothstep}(C_{\min}, 2 C_{\min}, C(\sigma_{\text{phys}}))$ so near-flat plains ($k_1 \approx k_2 \approx 0$, where $\arctan\frac{k_1+k_2}{k_1-k_2}$ is numerically undefined) map cleanly to a neutral flat bin rather than amplifying sensor quantization noise.

##### Guardrail C.2 — Preventing Conditioning Leakage & Inference Contradictions Across Layers A, B, and C
Because Layers A ($\mathbf{C}_{\text{spatial}}$), B ($\mathbf{c}_{\text{regime}}$), and C ($\boldsymbol{\tau}$) inject overlapping physical information through three distinct pathways, naive training causes two failure modes:
- **Failure Mode 1 (Target Checksum Shortcut on Layer C):** If $\boldsymbol{\tau}$ is computed directly from the ground-truth target patch $\tilde{Z}_{\text{gt}}$ during training, $\boldsymbol{\tau}$ acts as an exact 48-dimensional statistical checksum of the answer. The U-Net learns to rely on cross-attention to $\boldsymbol{\tau}$ to satisfy slope/hypsometry distributions while ignoring the macro physics and regime controls in Layers A and B.
- **Failure Mode 2 (Inference-Time Contradictions & Micro-Ripples):** At runtime, if an artist selects a steep biome preset $\boldsymbol{\tau}$ over a region where Layer A's macro relief $(\tilde{L}_{\text{mean}} - \tilde{L}_{p05})$ implies a flat plain, an unregularized U-Net resolves the contradiction by hallucinating high-frequency micro-ripples across the plain just to populate the steep slope histogram bins of $\boldsymbol{\tau}$.

Resolve both failure modes with three coupled mechanisms:
1. **Non-Overlapping Same-Regime Exemplar Extraction (`Lochner et al. 2023` StyleDEM Protocol):**
   During training on patch $i$ at spatial location $\mathbf{x}_i$, **never** extract $\boldsymbol{\tau}$ from patch $i$. Instead, sample $\boldsymbol{\tau}$ from a spatially disjoint exemplar patch $j \neq i$ ($\|\mathbf{x}_i - \mathbf{x}_j\| > 2\,W_{\text{patch}}$) drawn from a K-nearest-neighbor pool sharing a compatible macro physical regime ($\|\mathbf{c}_{\text{regime},i} - \mathbf{c}_{\text{regime},j}\|_2 < \epsilon_{\text{reg}}$ and similar macro relief $\Delta \tilde{L}$), plus small Dirichlet bin jitter. Consequently, $\boldsymbol{\tau}$ is only ever a *regional geomorphological style prior*, never a target patch checksum.
2. **Asymmetric Conditioning Dropout (`40–50%` on Layer C):**
   Replace uniform CFG dropout with **asymmetric per-layer dropout**:
   - **Layer A ($\mathbf{C}_{\text{spatial}}$):** $p_A = 0.05\text{–}0.10$ (macro elevation statistics $\tilde{L}_{\text{mean}}, \tilde{L}_{p05}$ remain always present; auxiliary `Q_river`/`K_lith` drop at $0.10$),
   - **Layer B ($\mathbf{c}_{\text{regime}}$):** $p_B = 0.15$ (enables regime CFG steering),
   - **Layer C ($\boldsymbol{\tau}$):** **$p_C = 0.40\text{–}0.50$** dropped independently of Layers A and B.
   Forcing the U-Net to denoise without $\boldsymbol{\tau}$ on nearly half of all training steps guarantees that the network learns to synthesize physically valid slope and curvature distributions from Layers A + B alone, relegating $\boldsymbol{\tau}$ to an optional stylistic residual.
3. **Inference-Time Macro-Relief Compatibility Projection:**
   Before feeding an artist-chosen preset $\boldsymbol{\tau}_{\text{artist}} = [H_{\text{slope}}, H_{z_{\text{norm}}}, H_{S_I}]$ into cross-attention at runtime, project $H_{\text{slope}}$ onto the physically realizable slope envelope implied by Layer A's local macro relief $\Delta L_{\text{macro}}(x,y) = L_{\text{mean}}(x,y) - L_{p05}(x,y)$ and Layer B's gravity/repose limit $\tan\theta_{\text{repose}}(\tilde{g}, K_{\text{lith}})$ via Wasserstein-1 (1D quantile) transport toward the regime-predicted prior $\hat{H}_{\text{slope}}(\Delta L_{\text{macro}}, \mathbf{c}_{\text{regime}})$, and scale Layer C cross-attention guidance weight $w_{\tau} \in [0, 1.5]$ down automatically whenever $D_{\text{KL}}(H_{\text{slope}} \,\|\, \hat{H}_{\text{slope}})$ exceeds a contradiction threshold.

### 1.3 Training Protocol for Reliable Multi-Body Generalization
1. **Asymmetric Factorized Classifier-Free Guidance (`Borg 2026`, `Khanna 2024`, `Lochner 2023`):** Train with the asymmetric dropout schedule above ($p_A = 0.10$, $p_B = 0.15$, $p_C = 0.45$ on neighbor-sampled $\boldsymbol{\tau}_{\text{nbr}}$). At inference, this enables **compositional score mixing** where macro physics leads and $\boldsymbol{\tau}$ steers style without overriding relief:
   $$\tilde{\boldsymbol{\epsilon}}_\theta = \boldsymbol{\epsilon}_\theta(\mathbf{Z}_t, \mathbf{C}_{\text{spatial}}, \varnothing, \varnothing) + w_{\text{reg}}\!\left(\boldsymbol{\epsilon}_\theta(\mathbf{Z}_t, \mathbf{C}_{\text{spatial}}, \mathbf{c}_{\text{regime}}, \varnothing) - \boldsymbol{\epsilon}_\theta(\mathbf{Z}_t, \mathbf{C}_{\text{spatial}}, \varnothing, \varnothing)\right) + w_{\tau}\!\left(\boldsymbol{\epsilon}_\theta(\mathbf{Z}_t, \mathbf{C}_{\text{spatial}}, \mathbf{c}_{\text{regime}}, \boldsymbol{\tau}_{\text{proj}}) - \boldsymbol{\epsilon}_\theta(\mathbf{Z}_t, \mathbf{C}_{\text{spatial}}, \mathbf{c}_{\text{regime}}, \varnothing)\right)$$
2. **Spatial CutMix Across Regimes (`Maesumi et al. 2024` *One Noise*):** During training, composite pairs of real or synthetic terrain patches across random smooth masks (e.g., Earth dissected plateau transitioning into Lunar mare cratering, or Mars outflow canyon entering desert dunes) while blending their $\mathbf{c}_{\text{regime}}(x,y)$ maps spatially. As shown in `Maesumi et al. (2024)`, CutMix forces local convolutional/attention receptive fields to synthesize coherent morphological transitions never seen jointly in Nature.
3. **Offline Synthetic Bootstrapping for Data-Scarce Regimes (`Borg 2026` Sec. 8):** Generate `2,000–5,000` $512^2$ heightfield patches offline for exotic landforms lacking dense 30–90 m orbital DEMs:
   - Coupled solar radiation–sublimation instability PDE (`Moores et al. 2017`) for kilometer-scale methane-ice blades (`Tartarus Dorsa`),
   - Gravity-scaled power-law impact crater bombardment + ballistic ejecta aprons + viscous relaxation for low-gravity icy satellites,
   - `Yang et al. (2025)` (*Arenite*) stress-erosion MPM heightfield projections for extreme stratified sandstone hoodoos/buttes/arches,
   - `Perche et al. (2025)` vector skeletons for Europa-style cycloidal double ridges and Voronoi chaos plate rafting.

---

## 2. Reconciling the Frequency Extrema: The "Missing Middle" Band-Pass Architecture

### 2.1 Multi-Octave Spectral Decomposition (Two-Octave Missing Middle + Fourier-Masked Training)
Do **not** downsample the entire Missing Middle down to the coarsest planetary Nyquist limit (`~400–600 m` wavelength on `200–300 m/px` global rasters). Doing so would discard the crisp high-frequency crater rims, maria/megaregolith dichotomy, and dry aeolian dunes available in Lunar (`SLDEM`/`Kaguya`/`LROC NAC`) and Martian (`CTX`/`HiRISE`) stereo DEMs.

Instead, combine `Goslin (2026)`'s Laplacian pyramid (Eq. 8), `Lochner (2023)`'s coarse-to-fine cascade, and `DiffusionSat` (`Khanna 2024` Eqs. 2–3) GSD conditioning to split $H_{\text{mid}}(\mathbf{x})$ into **two spectral octaves**:

$$\tilde{Z}(\mathbf{x}) = \underbrace{\tilde{L}_{\text{macro}}(\mathbf{x})}_{\lambda > 2\times 10^4\text{ m (PlanetLab Physics)}} + \underbrace{H_{\text{mid},1}(\mathbf{x})}_{\lambda \in [400\text{ m}, \, 2\times 10^4\text{ m}]\text{ (Octave 1)}} + \underbrace{H_{\text{mid},2}(\mathbf{x})}_{\lambda \in [30\text{ m}, \, 800\text{ m}]\text{ (Octave 2)}} + \underbrace{H_{\text{high}}(\mathbf{x})}_{\lambda < 30\text{ m (GPU NoiseGraph)}}$$

1. **Octave 1 — Meso-Macro ($\Delta x_1 \approx 180\text{–}200\text{ m/px}$, $\lambda \in [400\text{ m}, \, 2\times 10^4\text{ m}]$):**
   - **Training Corpus:** All global planetary DEMs simultaneously — Mars (`HRSC+MOLA 200 m`), Moon (`SLDEM/LOLA 59–200 m`), Ceres (`135 m`), Vesta (`60–93 m`), Enceladus (`200 m`), Pluto (`300 m` resampled), Mercury (`250 m` quads), and `MERIT 90 m` / `ETOPO` Earth wilderness.
   - **What it learns:** Stagnant-lid grabens and volcanic constructs, catastrophic outflow flood valleys, complex central-peak crater basins, and 3rd–5th order drainage topology—scales where terrestrial human settlement noise on Earth is sub-pixel and cross-body tectonic/macro-relief coverage is densest.
   - **Shared-Nyquist $\boldsymbol{\tau}$ (`Guardrail C.1`):** Applies directly here so global style histograms compare identical physical wavelengths across all bodies.
2. **Octave 2 — Meso-Fine ($\Delta x_2 \approx 15\text{–}30\text{ m/px}$, $\lambda \in [30\text{ m}, \, 800\text{ m}]$, conditioned on $Z_1 = \tilde{L}_{\text{macro}} + H_{\text{mid},1}$):**
   - **Training Corpus:** Preserves full native detail from high-resolution non-terrestrial and purged terrestrial surveys:
     - **Moon (`Kaguya TC v2 7–10 m` over `118,379` STAC tiles, `SLDEM2015 59 m`, `LOLA Polar 10–30 m`, `LROC NAC 2–5 m`):** Captures the exact physical contrast between **dense, competent basaltic maria** (thin regolith $h_{\text{sed}}$, higher $K_{\text{lith}}$, crisp wrinkle ridges, sinuous rilles, sharper small-crater rims) and **low-density, impact-gardened highland megaregolith** (deep unconsolidated $h_{\text{sed}}$, lower $K_{\text{lith}}$, diffused equilibrium crater slopes).
     - **Mars (`MRO CTX 18–20 m` over `44,628` STAC tiles, `HiRISE 1–2 m` over `>1,000` targeted sites):** Captures cold, low-atmosphere **dry aeolian geomorphology** (yardangs, transverse aeolian ridges, barchan/star dunes, layered sedimentary scarps, wind-etched crater floors) independent of Earth rainfall/vegetation.
     - **Earth (`FABDEM v1-2 30 m` / `USGS 3DEP 10 m` — Strictly Wilderness-Purged):** Filtered to exclude cities, agriculture, roads, mines, dams, and dense forest canopies (retaining bare-rock alpine, hyper-arid desert, polar dry valleys, and basaltic volcanic fields; **Section 3.1 of DEM Ingestion Plan**), and sample-balanced so Earth atmospheric tiles do not outnumber airless Lunar + dry Martian tiles at Octave 2.
3. **Fourier Nyquist Loss Masking (for Unified / Mixed-Resolution Training):**
   Rather than throwing away fine pixels or maintaining disconnected weights, coarse-resolution bodies can still co-train inside an Octave-2 (or unified GSD-conditioned `DiffusionSat`) network via **2D Fourier spectral masking** of the velocity/noise loss:
   $$\mathcal{L}_{\text{spec}} = \mathbb{E}\left[ \left\| \mathcal{F}^{-1}\!\Big( \mathbf{M}_{\text{Nyq}}\!\left(\mathbf{k}; \, \Delta x_{\text{native}}\right) \odot \mathcal{F}\!\left[\mathbf{v}_{\text{pred}} - \mathbf{v}_{\text{gt}}\right] \Big) \right\|_2^2 \right], \qquad M_{\text{Nyq}}(\mathbf{k}; \Delta x_{\text{native}}) = \sigma_{\text{cos}}\!\left(\frac{\pi}{\Delta x_{\text{native}}} - \|\mathbf{k}\|_2\right)$$
   where $\mathbf{M}_{\text{Nyq}} \to 0$ cleanly above the source sensor's true physical Nyquist wavenumber $\pi / \Delta x_{\text{native}}$ while $\Delta x_{\text{native}}$ is passed into the noise/metadata embedding (`DiffusionSat` Eq. 2–3) during training and locked to target $\Delta x_{\text{target}} = 15\text{–}30\text{ m}$ at inference. Consequently, `200–300 m` bodies supervise low/mid wavenumbers without teaching the denoiser to blur `7–20 m` Lunar/Martian micro-topography.

### 2.2 Reconciling Boundary 1: Macro Physics ($10^4\text{ m}$) $\leftrightarrow$ Middle Diffusion ($10^2\text{ m}$)

A naive diffusion model outputs absolute height $\tilde{Z}$ directly, which causes **global drift** (violating continental mass conservation, shifting sea levels, and breaking river outlets). Fix this with three coupled invariants:

1. **Exact Low-Frequency Orthogonal Projection (`Goslin 2026` Sec. 5.2):**
   Define the low-pass projection operator $\mathcal{P}_{\text{low}}(\cdot) = \operatorname{Upsample}_k(G_\sigma * \operatorname{Downsample}_k(\cdot))$ (e.g., $8\times$ downsampling with $\sigma=5$ Gaussian blur separating scales around $\sim 10^4\text{ m}$).
   - During **training**, split every ground-truth DEM tile $\tilde{Z}_{\text{gt}}$ into $\tilde{L}_{\text{gt}} = \mathcal{P}_{\text{low}}(\tilde{Z}_{\text{gt}})$ and the band-limited residual $H_{\text{mid,gt}} = \tilde{Z}_{\text{gt}} - \tilde{L}_{\text{gt}}$ (whose error variance is **$30\times$ smaller** than raw $\tilde{Z}$).
   - During **inference**, supply $\tilde{L}_{\text{phys}}$ directly from `PlanetLab` Steps 3–7, run the diffusion/consistency model to predict $\hat{H}_{\text{mid}}$, and **project out any residual low-frequency drift**:
     $$H_{\text{mid}}^{\perp} = \hat{H}_{\text{mid}} - \mathcal{P}_{\text{low}}(\hat{H}_{\text{mid}}), \qquad \tilde{Z}_{\text{meso}} = \tilde{L}_{\text{phys}} + H_{\text{mid}}^{\perp}$$
     Because $\mathcal{P}_{\text{low}}(H_{\text{mid}}^{\perp}) \equiv 0$, diffusion **cannot alter macro-scale mean elevation, tectonic shelf volumes, endorheic sea levels, or continental divides**.
2. **Phase-Locking Across the Macro/Middle Cutoff:**
   Zero-mean residuals alone can still misalign a synthesized canyon wall from `PlanetLab`'s trunk river centerline. Enforce spatial phase locking via:
   - **High-Resolution River Conditioning (`Borg 2026` Sec. 5):** Rasterize `PlanetLab`'s upstream accumulation $Q_{\text{river}}$ at the meso grid resolution ($\Delta x \approx 90\text{ m}$) and apply `CFG = 3.0` on $Q_{\text{river}}$ where $I_{\text{fluv}} > 0$.
   - **Analytical-Erosion / Breached SDEdit Initialization (`Tzathas 2024` + `Jain 2026` Sec. 5.3):** Rather than denoising $H_{\text{mid}}$ from pure $t = 1.0$ Gaussian noise, optionally initialize $H_{\text{mid}}$ from a fast `Tzathas (2024)` / `Schott (2024)` coarse-to-medium stream-power amplification draft noised only to $t_0 \in [0.25, 0.45]$.
3. **Regime-Gated In-Loop Hydrological & Geomorphological Guidance (`Jain 2026` Eqs. 5–8):**
   At denoising steps where $I_{\text{fluv}} > 0$, evaluate `FastFlow` GPU pointer-jumping depression breaching on $\mathcal{D}_\sigma(\tilde{L}_{\text{phys}} + \hat{H}_{\text{mid},0})$ with weight $\lambda_{\text{hyd}} \propto I_{\text{fluv}}$.
   - **Crucial Alien Gate:** On airless cratered moons ($I_{\text{fluv}} = 0$, $I_{\text{crater}} > 0$) or volcanic patera/karst terrains, $\lambda_{\text{hyd}} = 0$ so guidance never carves spurious rivers through crater rims. Replace $\mathcal{L}_{\text{geo}}$ with target slope/shape-index moments matching $\boldsymbol{\tau}$.
4. **Seamless Spherical Tiling (`Goslin 2026` + `Borg 2026`):**
   Operate on the 6 faces of a quadsphere (or latitude-stretched equal-area windows) using `InfiniteDiffusion` lazy window accumulation with separable linear weights $W_i(u,v) = w(u)w(v)$ (`Goslin 2026` Eq. 4) and 1–2 step consistency distillation (or `SpotDiffusion` 2D tile shifts during iterative DDIM).

### 2.3 Reconciling Boundary 2: Middle Diffusion ($10^2\text{ m}$) $\leftrightarrow$ Micro GPU Noise ($<10^2\text{ m}$)

Adding uniform fBm noise directly on top of a diffusion heightfield $\tilde{Z}_{\text{meso}}$ creates "bumpy plastic" roughness across flat playas, lakes, and lunar maria (`Sun 2025 LD-DEM` failure mode) and misaligns micro-crags relative to diffusion-generated cliff faces.

Bridge the $10^2\text{ m} \to 10^{-1}\text{ m}$ boundary using **Descriptor-Steered Non-Stationary Octave Synthesis** (`Argudo 2025`, `Guerin 2022`, `Grenier 2023`):

1. **Fast $O(N)$ GPU Scale-Normalized Meso-Descriptor Extraction (`Argudo 2025` Sec. 2–4, `<3 ms` on $2048^2$):**
   Immediately after decoding $Z_{\text{meso}} = f^{-1}(\tilde{Z}_{\text{meso}})$ alongside the auxiliary physical state channels $\mathbf{Y}_{\text{meso}}(\mathbf{x})$ (Section 3.2), compute resolution-invariant differential and landform tensors on the GPU using the same scale-normalized Gaussian derivative operator $\mathcal{H}_{ij}(\mathbf{x}; \sigma_{\text{phys}}) = \sigma_{\text{phys}}^2 (\partial_{ij} G_{\sigma_{\text{phys}}} * Z_{\text{meso}})$ (eliminating grid-spacing dependence):
   - Gradient norm (slope) $S = \|\nabla (G_{\sigma_{\text{phys}}} * Z_{\text{meso}})\|$ and contour-tangent azimuth $\theta_{\text{iso}} = \operatorname{atan2}(\partial_x Z_{\text{meso}}, -\partial_y Z_{\text{meso}})$,
   - Scale-normalized principal curvatures $(k_1(\sigma_{\text{phys}}), k_2(\sigma_{\text{phys}}))$, shape index $S_I(\sigma_{\text{phys}}) \in [-1, +1]$, and curvedness $C(\sigma_{\text{phys}})$,
   - Meso-scale flow accumulation $A_{\text{meso}}$ and sky openness $\phi_L$ (identifying exposed frost/wind-scoured ridges vs. sheltered talus hollows).
2. **Band-Limited High-Pass Slang `IOctaveRule` Modulation:**
   Restrict `NoiseGraph` micro octaves strictly to wavenumbers above the diffusion Nyquist cutoff ($k > k_{\text{Nyquist,mid}} \approx \frac{1}{2 \Delta x_{\text{mid}}}$) and modulate every octave's amplitude, anisotropy, and terracing profile by both the meso-scale geometric descriptors and the diffusion-predicted surface physical state $(h_{\text{sed}}, d_{\text{weather}}, \phi_{\text{clast}})$:
   $$H_{\text{high}}(\mathbf{x}) = \psi_{\text{flat}}(S(\mathbf{x})) \cdot \psi_{\text{alluvial}}(A_{\text{meso}}(\mathbf{x}), S(\mathbf{x})) \sum_{j=0}^{J-1} \gamma^j \, \mathcal{G}\!\left(2^j \mathbf{x}; \, \theta_{\text{iso}}(\mathbf{x}), \, S_I(\sigma_{\text{phys}}), \, h_{\text{strat}}(\mathbf{x}), \, h_{\text{sed}}(\mathbf{x}), \, d_{\text{weather}}(\mathbf{x})\right)$$
   where:
   - **Flat-Plain Roughness Gate (`LD-DEM` Fix):** $\psi_{\text{flat}}(S) = \operatorname{smoothstep}(S_0, S_1, S)$ attenuates high-frequency rock crags to near-zero on dead-flat lunar maria, dry salt pans, and floodplains ($S < S_0$), eliminating synthetic sensor-like pebble noise on flat basins.
   - **Anisotropic Ridge/Scarp Alignment & Regolith Switch:** Oriented Gabor/gradient-warped noise $\mathcal{G}$ stretches wave crests parallel to $\theta_{\text{iso}}(\mathbf{x})$ along steep ridges ($S_I > 0.2$) and perpendicular to drainage channels inside concave gullies ($S_I < -0.3$). Where $h_{\text{sed}} \to 1$, `IOctaveRule` attenuates angular bedrock fracture octaves in favor of soft wind/water ripples and talus cones matching the Megascans material class (Section 3.4).
   - **Stratigraphic Benching & Talus Clamp:** When $h_{\text{strat}} > 0$ and $S > S_{\text{cliff}}$ with low sediment cover ($h_{\text{sed}} < 0.3$), apply a smooth step-terrace transfer (`Cordonnier 2016/2018`, `Braun 2025`) to $Z_{\text{meso}} + H_{\text{high}}$, followed by a local thermal angle-of-repose clamp $\|\nabla Z_{\text{final}}\| \le \tan\theta_{\text{repose}}(g, K_{\text{lith}}, h_{\text{sed}})$ so micro-noise never creates unphysical vertical overhangs on loose regolith or sand.

---

## 3. Unified Physical State Output Channels, Seasonal Modulation & Quixel Megascans (`DINOv2`) Catalog-Key Bridge

### 3.1 Why Elevation-Only Diffusion Leaves a Texturing & Scattering Gap
As demonstrated in our `DocParse` literature review by [`BornePons2025_MESA_TextDrivenTerrainDiffusion.md`](file:///C:/SoftwareDev/DocParse/results/BornePons2025_MESA_TextDrivenTerrainDiffusion.md) (*MESA*, `DOC-64`), [`Higo2025_TerraFusion_LatentDiffusionTerrain.md`](file:///C:/SoftwareDev/DocParse/results/Higo2025_TerraFusion_LatentDiffusionTerrain.md) (*TerraFusion*, `DOC-65`), and [`Borg2026_TerrestrialPlanetsDiffusion.md`](file:///C:/SoftwareDev/DocParse/results/Borg2026_TerrestrialPlanetsDiffusion.md) (`DOC-61`), generating a scalar elevation field $H_{\text{mid}}$ alone and relying on ad-hoc slope/altitude splatting rules downstream causes visual and physical mismatches:
1. **Morphology-Material Misalignment (`MESA` & `TerraFusion`):** Post-hoc slope texturing cannot distinguish an active talus scree apron from a wind-scoured aeolian dune slipface or a glacially polished roche moutonnée when they share the same local slope angle $S$.
2. **Distant-to-Near LOD Disconnect:** At orbital or mid-range views ($\Delta x \approx 30\text{–}250\text{ m}$), fine `NoiseGraph` micro-geometry ($<10\text{ m}$) is not yet resolved; surface appearance must carry the geological signature of sub-pixel rock fracture, sediment cover, and weathering, which must then match the 3D rock meshes and procedural micro-noise that appear as the camera approaches.
3. **Lack of Physical State Continuity (`Braun 2025`, `Janner 2024/2026`, `Paris 2019/2024`):** `PlanetLab` macro physics simulates regolith/sediment flux, chemical weathering, and moisture, while `NoiseGraph` and rock scattering need local sediment mantle thickness, rock durability/fracture state, and moisture/frost at the meso scale.

### 3.2 Multi-Channel Meso Physical State Output Tensor $\mathbf{Y}_{\text{meso}}(\mathbf{x})$
Following the dual-head / shared-backbone paradigm of `MESA` (`Borne-Pons et al. 2025` Eq. 6) and `TerraFusion` (`Higo et al. 2025` Eqs. 3–5) — but replacing raw baked RGB satellite pixels (which contain lighting/shadow artifacts and fail on non-Earth bodies) with **intrinsic physical state scalars** — expand the meso-diffusion output from 1 channel to a **6-channel Meso Physical State Tensor** $\mathbf{Y}_{\text{meso}}(\mathbf{x}) \in \mathbb{R}^{6 \times H \times W}$:

| Channel | Symbol | Range / Units | Physical Meaning & Upstream/Downstream Contract | Supervision Source During Training |
| :---: | :--- | :---: | :--- | :--- |
| `0` | $H_{\text{mid}}^{\perp}(\mathbf{x})$ | $\text{m}^{1/2}$ | Zero-mean band-pass elevation residual ($\lambda \in [10^2, 2\times 10^4]\text{ m}$) after orthogonal low-pass projection (`Goslin 2026`). | Ground-truth DEM residual $\tilde{Z}_{\text{gt}} - \mathcal{P}_{\text{low}}(\tilde{Z}_{\text{gt}})$. |
| `1` | $h_{\text{sed}}(\mathbf{x})$ | $[0, 1]$ | **Normalized Loose Sediment / Regolith Mantle Fraction** ($1 - \exp(-d_{\text{sed}} / d_0)$): separates bare bedrock outcrops ($h_{\text{sed}} \approx 0$) from talus cones, alluvial fans, dune sheets, and lunar megaregolith ($h_{\text{sed}} \to 1$). | Analytical equilibrium transport/repose proxy (`Janner 2024/2026` `DOC-18`/`DOC-20`, `Paris 2019/2024` `DOC-15`/`DOC-19`) + synthetic solver ground truth. |
| `2` | $d_{\text{weather}}(\mathbf{x})$ | $[0, 1]$ | **Chemical / Duricrust / Thermal Weathering & Fracture Index:** measures intact unweathered bedrock ($0$) vs. fractured/saprolite/duricrust-cemented or space-weathered regolith ($1$). | `Braun (2025)` (`DOC-49`) duricrust/shielding model, `Yang (2025)` (*Arenite* `DOC-86`) damage $b(\mathbf{x})$, or surface exposure age proxy. |
| `3` | $\phi_{\text{clast}}(\mathbf{x})$ | $[0, 1]$ | **Dominant Surface Grain / Clast Scale & Angularity Proxy:** ranges from fine silt/sand/dust ($0.0$) through rounded fluvial cobbles ($0.5$) to coarse angular talus boulders / columnar basalt blocks ($1.0$). | Stream-power shear stress $\tau_b \propto A_{\text{meso}}^{m} (\tan S)^n$ (`Cordonnier 2017`) + curvature concavity $S_I(\sigma_{\text{phys}})$. |
| `4` | $w_{\text{moist}}(\mathbf{x})$ | $[0, 1]$ | **Surface Wetness / Pore Saturation / Evaporite Index:** liquid moisture or brine saturation in valleys/playas (`0` on desiccated/airless bodies). | Meso `TWI(x,y)`, `Q_river`, and `ERA5-Land` / `PlanetLab` soil moisture. |
| `5` | $s_{\text{vol}}(\mathbf{x})$ | $[0, 1]$ | **Volatile Frost / Snow / Ice Mantle Fraction:** H$_2$O snow/glacier ice on Earth/Mars, or CH$_4$/N$_2$/CO$_2$ frost on Pluto/Triton/Mars poles. | Insolation openness $\phi_L$, elevation lapse $T_{\text{tile}}$ (`Kanai 2024` Eq. 13), and sublimation index $I_{\text{sub}}$ (`Moores 2017`). |

**Shared-Backbone Dual-Head Architecture (`MESA` / `TerraFusion` Adaptation):**
- The U-Net shares its central blocks across geometry and physical surface state so talus cones ($h_{\text{sed}} \uparrow, \phi_{\text{clast}} \uparrow$), bedrock cliffs ($h_{\text{sed}} \to 0, d_{\text{weather}} \downarrow$), and alluvial braids ($w_{\text{moist}} \uparrow, \phi_{\text{clast}} \in [0.2, 0.5]$) are phase-locked to the exact pixel with $H_{\text{mid}}^{\perp}(\mathbf{x})$.
- During training on planetary DEMs where only elevation is directly measured, channels `1–5` are supervised via deterministic physical equilibrium forward operators evaluated on the ground-truth DEM + climate/lithology rasters (with masked $v$-prediction loss from `MESA` Eq. 6 where auxiliary channels are unobserved).

### 3.3 Seasonal & Orbital-Cycle Modulation (`Kanai et al. 2024` `DOC-88` + `Borg et al. 2026` `DOC-61`)
Our `DocParse` corpus includes [`Kanai2024_SeasonalTerrainKoppenConditioning.md`](file:///C:/SoftwareDev/DocParse/results/Kanai2024_SeasonalTerrainKoppenConditioning.md) (`DOC-88`, *"Seasonal Terrain Texture Synthesis via Köppen Periodic Conditioning"*) as well as [`Borg2026_TerrestrialPlanetsDiffusion.md`](file:///C:/SoftwareDev/DocParse/results/Borg2026_TerrestrialPlanetsDiffusion.md) (`DOC-61`) and [`BornePons2025_MESA_TextDrivenTerrainDiffusion.md`](file:///C:/SoftwareDev/DocParse/results/BornePons2025_MESA_TextDrivenTerrainDiffusion.md) (`DOC-64`), which directly address seasonal and orbital-phase surface variation:
1. **Hemisphere- & Calendar-Invariant Orbital Phase Ordering (`Kanai 2024` Eqs. 1–3):**
   Rather than conditioning on a fixed Earth calendar month index $m \in \{1..12\}$ (which breaks between Northern/Southern hemispheres and is meaningless on exoplanets with arbitrary orbital eccentricity or obliquity), discretize the planet's orbital year into $K = 12$ orbital phase bins and **cyclically permute** the annual temperature $\mathbf{T}_{\mathcal{S}_m}$, precipitation/condensation $\mathbf{P}_{\mathcal{S}_m}$, and topographically ray-cast direct solar insolation $\mathbf{S}_{\mathcal{S}_m}$ sequences so the target orbital phase $m$ always appears at index `0`:
   $$\mathcal{S}_m = \{m, \, M(m), \, M(m+1), \, \dots, \, M(m+K-2)\}, \qquad M(i) = (i \bmod K) + 1$$
2. **Orographic Temperature Lapse Correction (`Kanai 2024` Eq. 13):**
   Adjust local meso temperature per pixel using the planet's dry/moist adiabatic lapse rate $\Gamma_{\text{body}} = -g / c_p$ (generalizing Earth's $\Gamma_{\oplus} = -0.006^\circ\text{C}\,\text{m}^{-1}$):
   $$T_{\text{local}}(\mathbf{x}, m) = T_{\text{macro}}(\mathbf{x}, m) + \Gamma_{\text{body}} \cdot \left(Z_{\text{meso}}(\mathbf{x}) - Z_{\text{macro}}(\mathbf{x})\right)$$
3. **Köppen Periodic Denormalization (KPD) & Sub-Season Feature Interpolation (`Kanai 2024` Eqs. 7–10):**
   Inject the periodic climate tensor $\mathbf{X}_m = \operatorname{Concat}(Z_{\text{meso}}, \mathbf{T}_{\mathcal{S}_m}, \mathbf{P}_{\mathcal{S}_m}, \mathbf{S}_{\mathcal{S}_m})$ via spatial modulation layers $\operatorname{KPD}(h, \mathbf{X}_m) = \gamma(\mathbf{X}_m)\odot\hat{h} + \beta(\mathbf{X}_m)$. To animate continuous seasonal progression between orbital phases $m$ and $m+1$ for fractional time $t \in [0, 1]$, linearly interpolate the modulation tensors in feature space:
   $$\beta'(t) = (1 - t)\beta_m + t\beta_{m+1}, \qquad \gamma'(t) = (1 - t)\gamma_m + t\gamma_{m+1}$$
   As `Kanai et al. (2024)` show, interpolating $(\beta', \gamma')$ produces physically coherent, elevation- and aspect-dependent frost creep, snowline retreat, and playa drying across mountain slopes without ghosting or cross-dissolve artifacts.

### 3.4 Bridging Meso Physical State to Quixel Megascans (`DINOv2`) Catalog Keys & High-Frequency Noise
To leverage the **Quixel Megascans** library (3D rock/cliff assemblies, talus scatter, and PBR surface materials) across both distant orbital/mid-altitude views and close-up procedural noise, unify the meso diffusion outputs, `NoiseGraph`, and Megascans asset retrieval around a **shared Physical-Semantic Catalog Key**:

```
PlanetLab Macro Physics ──► AlienPlanets Meso Diffusion ──► Unified Physical State Y_meso(x) + Descriptors D_meso(x)
  (L_mean, K_lith, Q, c_reg)   (U-Net + KPD Seasonal Mod)       │
                                                                ├──► [1] Distant/Mid LOD: Megascans PBR Texture & LUT Blending
                                                                ├──► [2] Near LOD Scatter: Megascans 3D Rock Assembly Instancing
                                                                └──► [3] Micro Geometry: Slang IOctaveRule (NoiseGraph <100 m)
```

#### Step 1 — Offline Megascans Asset Indexing with `DINOv2` + Geological/Physical/Color Keys
For every Megascans surface material and 3D rock asset $a \in \mathcal{A}$, precompute a compact, normalized **Composite Catalog Key** $\mathbf{k}_a \in \mathbb{R}^{128}$ stored in a GPU-resident flat vector index / LUT:
$$\mathbf{k}_a = \Big[\underbrace{\hat{\mathbf{e}}_{\text{DINOv2}}(a)}_{\mathbb{R}^{64\text{ (structural/fracture)}}}, \; \underbrace{\mathbf{p}_{\text{geo}}(a)}_{\mathbb{R}^{24\text{ (geological)}}}, \; \underbrace{\mathbf{p}_{\text{phys}}(a)}_{\mathbb{R}^{24\text{ (physical state)}}}, \; \underbrace{\mathbf{p}_{\text{color}}(a)}_{\mathbb{R}^{16\text{ (mineral/albedo)}}}\Big]$$
1. **`DINOv2` Structural & Fracture Tensor $\hat{\mathbf{e}}_{\text{DINOv2}}(a) \in \mathbb{R}^{64}$:**
   - Render each 3D rock mesh (or displacement + normal + cavity map for surfaces) under standardized unlit/matcap multi-azimuth views and normal-map encodings (stripping baked albedo color so `DINOv2` focuses purely on **3D morphological structure**).
   - Extract `DINOv2` (`ViT-L/14` register tokens + patch covariance statistics) and project via PCA/whitening to $64$ dimensions. This embedding naturally clusters **geological fracture habits**: hexagonal basalt columns, conchoidal obsidian/ice fracture, rounded fluvial cobbles, exfoliated granite domes, cross-bedded sandstone slabs, and vesicular scoria.
2. **Geological Parameter Sub-Key $\mathbf{p}_{\text{geo}}(a) \in \mathbb{R}^{24}$:**
   - Quantifies rock class / compressive hardness $K_{\text{lith}} \in [0, 1]$, bedding stratification thickness & anisotropy $h_{\text{strat}}$, joint/cleavage plane density, clast roundness vs. angularity $\phi_{\text{clast}}$, and characteristic grain/feature scale $\ell_{\text{char}}$ (in meters).
   - *Bootstrapping tip:* Train a lightweight ridge-regression / MLP probe from $\hat{\mathbf{e}}_{\text{DINOv2}}(a)$ + Megascans metadata tags on a small labeled seed set to auto-populate $\mathbf{p}_{\text{geo}}(a)$ across large Megascans catalogs.
3. **Physical State Compatibility Sub-Key $\mathbf{p}_{\text{phys}}(a) \in \mathbb{R}^{24}$:**
   - Encodes the asset's valid physical regime envelope: admissible slope band $[S_{\min}, S_{\max}]$, loose sediment fraction $h_{\text{sed}}$, weathering/duricrust intensity $d_{\text{weather}}$, moisture/wetness $w_{\text{moist}}$, and frost/ice cover $s_{\text{vol}}$.
4. **Intrinsic Mineral Color & Reflectance Sub-Key $\mathbf{p}_{\text{color}}(a) \in \mathbb{R}^{16}$:**
   - CIELAB `(L*, a*, b*)` mean/covariance, macro roughness $(\mu_R, \sigma_R)$, and spectral iron-oxide / silicate / carbonate / ice absorption proxies (allowing dynamic palette re-tinting to match alien planetary mineralogy while preserving micro-contrast).

#### Step 2 — Runtime Catalog Key Query & Cross-Scale Coherence
At runtime, for any terrain location $\mathbf{x}$, assemble the **Terrain State Query Vector** from Layer A/B inputs, the meso-diffusion output $\mathbf{Y}_{\text{meso}}(\mathbf{x})$, and the scale-normalized GPU descriptors $\mathbf{D}_{\text{meso}}(\mathbf{x})$:
$$\mathbf{q}_{\text{terrain}}(\mathbf{x}) = \Big[\psi_{\text{proj}}\!\left(K_{\text{lith}}, h_{\text{strat}}, S_I(\sigma_{\text{phys}}), C(\sigma_{\text{phys}}), d_{\text{weather}}\right) \in \mathbb{R}^{64}, \; \mathbf{p}_{\text{geo}}(\mathbf{x}), \; \mathbf{p}_{\text{phys}}\!\left(\mathbf{Y}_{\text{meso}}(\mathbf{x}), S(\mathbf{x})\right), \; \mathbf{p}_{\text{color}}\!\left(\mathbf{x}, t_{\text{season}}\right)\Big]$$
where $\psi_{\text{proj}}$ is a small learned adapter mapping local geomorphological/lithological state into the `DINOv2` structural embedding subspace (`Maesumi et al. 2024` `DOC-87` spherical class/material embedding style).
- **Distant & Mid-Range Views (Before Fine Micro-Noise Resolves):** Top-$K$ softmax cosine similarity $\operatorname{softmax}(\mathbf{q}_{\text{terrain}}(\mathbf{x})^\top \mathbf{k}_a / \tau)$ selects and blends Megascans PBR material tiles (using variance-preserving histogram-blended triplanar/stochastic tiling), modulated seasonally by KPD outputs $(w_{\text{moist}}(\mathbf{x}, t), s_{\text{vol}}(\mathbf{x}, t))$.
- **Close-Up Micro-Noise (`NoiseGraph` `IOctaveRule`) & 3D Rock Scatter:** The **exact same** physical state scalars $\left(h_{\text{sed}}, d_{\text{weather}}, \phi_{\text{clast}}, K_{\text{lith}}, h_{\text{strat}}\right)$ and matched Megascans structural parameters drive:
  1. `NoiseGraph` high-pass procedural octaves ($\lambda < 10^2\text{ m}$): where $h_{\text{sed}} \to 1$, `NoiseGraph` switches from angular bedrock fracture octaves to smooth wind/water ripple or talus repose rules; where $d_{\text{weather}} \uparrow$, crest sharpness softens;
  2. Instanced 3D Megascans rock assemblies: scattered along cliff bases and talus aprons where $\phi_{\text{clast}}(\mathbf{x}) > 0.4$ and $\nabla S_I$ indicates a convex-to-concave footslope transition, guaranteeing that the 3D boulders appearing at close range have the exact same fracture habit (`DINOv2` cluster) and mineralogy as the distant terrain texture.

---

## 4. Audit of the Training Plan (2026-11-13, Claude Fable 5.2)

*Tail pointer: this section is the newest state of the plan. Where it disagrees with Sections 1 to 3, this section is
correct until an edit moves the fix into the section above.*

*What was checked: `Goslin 2026`, `Lochner 2023` and `MESA 2025` against the raw text in
`C:\SoftwareDev\DocParse\output_raw\cleaned_dumps`. `Maesumi 2024` against its summary only. The other citations were
not checked. No throughput number here is a measurement.*

### 4.1 Critical issues

1. **`P_low` is not a projection (Section 2.2, item 1).** `P_low` is downsample, Gaussian blur, upsample. It is not
   idempotent, so `P_low(H - P_low(H))` is not zero. The claim "`P_low(H_perp) = 0`" is false.
   - The training target is `(I - P)Z`. Inference applies `(I - P)` a second time. At the wavelength where the blur
     passes 50%, the output keeps 25% of the amplitude. This makes a dip at the 10 to 20 km seam.
   - `Goslin 2026` does not do this. He extracts `L` again from `L + H`, and he does not change `H`.
   - Fix: put the constraint on the coarse grid, `D(Z) = l`, where `D` is blur and downsample. Enforce it with two or
     three back-projection steps: `Z <- Z + U(l - D(Z))`.

2. **Mass is not conserved in signed-sqrt space (Sections 1.2 and 2.2).** A residual with zero mean in sqrt space does
   not have zero mean in meters, because `(L + H)^2` adds `E[H^2]`.
   - On the Moon, Mars and Pluto, `z = 0` is an arbitrary datum. The transform puts a kink at that contour, and it
     scales relief by `1 / (2 sqrt|z|)`, differently for each body.
   - Fix: split `Z` into `L` and `H` in linear meters. Then compress the residual only, for example
     `asinh(H / h0)`. `P_low` is then linear in meters, and the mean is preserved.

3. **Layer A leaks the target, and PlanetLab cannot supply it (Sections 1.2 and 2.2).** `Q_river` and `TWI` come from
   `MERIT Hydro` at 90 m, which is computed from the target DEM. `TWI` contains the target slope.
   - Section 2.2 tells PlanetLab to rasterize rivers at 90 m. At inference, the 90 m terrain does not exist yet.
   - Fix: compute every Layer A channel from `L_macro` only. Do this in training too.
   - `h_strat` and the orientation tensor have no data source in the ingestion plan. If they come from the target DEM,
     they leak too.

4. **The Layer C fix went too far (Guardrail C.2).** The exemplar patch is chosen by similar `c_regime` and similar
   macro relief. Thus `tau` contains almost no information that Layers A and B do not contain. With 45% dropout added,
   the model learns to ignore `tau`, and `w_tau` does nothing.
   - The "`Lochner 2023` StyleDEM protocol" is not from Lochner. His style vector comes from the terrain itself.
     StyleDEM is the model of `Perche 2023`.
   - Fix: compute `tau` from a larger window around the target (approximately 4 times the area), with jitter. That is
     a regional prior, and it still contains information.

5. **The pixel size is a body tag (Section 2.1, item 3).** Pluto and Mercury occur only with `dx_native` of 300 to
   665 m. The embedding thus identifies the body. At inference, "Pluto regime at 20 m" is a pair that the model did
   not see.
   - Fix: during training, degrade the high-resolution data to coarser sizes at random, with the applicable mask.
   - The mask uses pixel spacing, not effective resolution. `MOLA` between tracks, `CTX` stereo and the Pluto DEM are
     3 to 5 times coarser than their grids. Without a fix, the model learns interpolation blur as terrain.

6. **Channels 1 to 5 of `Y_meso` are functions of channel 0 and the conditioning (Section 3.2).** The model would
   learn to copy a formula, and the cost is five more diffusion channels.
   - Fix: compute these channels at runtime on the generated height, in the pass that Section 2.3 already has.
   - Keep learned channels only for synthetic data that has true solver state.
   - The same is true for the seasonal KPD layers (Section 3.3). A static DEM has no seasonal target.

### 4.2 Issues to correct before the full run

- **Guidance and distillation conflict.** The CFG formula in Section 1.3 needs four network passes for each step.
  `FastFlow` guidance needs many steps. Neither works with a consistency model of 1 or 2 steps unless the guidance is
  distilled in. `Goslin 2026` uses AutoGuidance, not CFG.
- **CutMix needs a spatial `c_regime`.** Layer B is a global vector. Make it a map, or remove CutMix. `Maesumi 2024`
  reports that blends of dissimilar structures become blurry.
- **`P_low` is given in pixels (8x, sigma = 5).** The half-amplitude wavelength is approximately 19 km at 90 m, 43 km
  at 200 m and 4 km at 20 m. Give the operator in meters for each octave.
- **Octave 2 needs conditioning augmentation.** Training on the true `Z_1` in parallel is correct. Add noise and blur
  to `Z_1`, or Octave 2 does not accept the sampled output of Octave 1.
- **Define `H_mid,2` as `Z_fine - Upsample(Z_1)` and nothing else.** The two bands in Section 2.1 overlap from 400 to
  800 m, and a second definition counts that band twice.
- **Flips and rotations must also transform the conditioning.** A rotation of 90 degrees negates `O_xx` and `O_xy`.
  A flip negates `O_xy`. The insolation phase must follow.
- **The sign of the shape index is not fixed.** With the Hessian eigenvalues of height, a bowl gives +1, which is
  opposite to Section 1.2. Add a unit test: a paraboloid bowl must give -1.
- **`tau` at sigma = 250 m cannot be computed on Mercury (665 m) or Pluto (300 m).** The kernel is smaller than one
  pixel. Mask those bins for coarse bodies. Also say which of the three scales each 16-bin histogram uses: three
  scales and three histograms give 144 values, not 48.
- **`c_regime` is almost a body ID.** Most rows are constant for a body. Approximately eight values of `g` do not
  teach a continuous function. Only the synthetic generators can fill that axis. `I_crater`, `I_volc` and `I_visco`
  have no label source.
- **The model will memorize the small bodies.** At 200 m and 512 x 512 patches, Enceladus gives approximately 120
  patches, Vesta approximately 130 and Europa 5. Hold out regions, not random tiles, for these bodies.
- **Venus (4.6 km) and Titan (1 km) give almost no supervised band at 200 m.** Remove them from the first corpus.
- **The lapse rate in Section 3.3 is inconsistent.** `-g / c_p` is the dry adiabatic rate (9.8 K/km on Earth). The
  quoted 6 K/km is the mean environmental rate.

### 4.3 Training time

`Goslin 2026` (Section 10 and Appendix E) reports two weeks on an RTX 3090 Ti, or one week on an RTX 5090, for one
pipeline: Earth only, one channel, one resolution. An RTX 4080 has approximately the speed of a 3090 Ti, with 16 GB
and not 24 GB. One week for two octaves is possible only with a smaller scope:

- **Remove the latent core and the autoencoder.** Goslin needs them to generate `L`. PlanetLab supplies `L`. Each
  octave is then near his decoder: 64 channels, multipliers `[1, 2, 3, 4]`, 128 x 128 crops, batch 64, 716,800 steps.
- **Remove the guide models and the Optuna sweeps of 300 runs** from the first pass.
- **Distill last.** It is 25,600 steps for each model.
- **Start Octave 2 from the Octave 1 checkpoint.**
- **Read cropped `float16` shards.** Do not decode GeoTIFF in the loader.
- **Measure steps per second in the first ten minutes** before you make a schedule.

The RX 6900 XT has no CUDA. DINOv2 on it needs ROCm on Linux, or ONNX Runtime with DirectML. Make sure that one of
them works before the plan depends on it.

### 4.4 Fast path

1. **Graft test, no training.** Add the residual `H` of a real tile to an `L` from PlanetLab, and look at the result
   in the engine. This is the best output that a perfect model can give. If it does not look good, change the design
   before you train.
2. **Leak tests, no training, a few hours.**
   - Test numerically that the low-pass constraint holds after back-projection.
   - Train a small classifier to find the body from `tau`, and from each Layer A channel.
   - Regress the slope histogram of the target from Layer A only.
   - A result above chance is a leak.
3. **Overfit test, approximately 20 minutes.** Train on 16 patches. The loss must collapse, and the samples must
   reproduce the patches.
4. **Smoke model, approximately one day (an estimate).**
   - Data: the Moon and Mars at 200 m. Both are in Tier 1.
   - Model: one height channel, `L_mean` and `L_p05` only, 64 channels, 128 x 128 crops, 30,000 to 50,000 steps, a
     sampler with 32 steps, no distillation.
   - Pass criteria: the radially averaged power spectrum agrees with held-out tiles across the seam; the
     back-projection error is small; the Moon `L` with the Mars regime changes the output.

### 4.5 What noise still does

Diffusion replaces noise for structure from approximately 100 m to 20 km. Noise keeps four jobs:

- **Detail below the diffusion pixel.** Diffusion covers approximately two decades of scale. From 30 m to 1 cm is
  more than three decades, and a camera on the ground sees all of them.
- **Synthetic training data.** The erosion-like noises (Jordan, de Carpentier) are low-cost generators for regimes
  that have no DEM (Section 1.3, item 3), and for the draft that SDEdit starts from (Section 2.2).
- **Macro layout and art direction.** `Goslin 2026` uses procedural noise for continental layout, because it gives
  the user control.
- **Far LOD and fallback.** A noise octave costs microseconds. A diffusion tile costs a large fraction of a second.

What changes: noise no longer has to imitate large-scale structure. The value of a noise function is now in
band-limited detail that the meso descriptors can steer.

### 4.6 Exotic landforms

- **A heightfield cannot make an overhang, an arch or a leaning spire.** No training data changes this. These are 3D
  features (SDF, voxel or mesh), placed with the meso descriptors, like the Megascans scatter but larger.
- **The model gives a prior over real terrain. Strangeness comes from steering.** These controls need no new data:
  - a steep `tau` on a flat `L`, which gives isolated monoliths;
  - a regime guidance scale above 1, which pushes past the data (with a risk of ringing);
  - a low `g`, if the synthetic generators fill that axis;
  - one global orientation field, so that all features lean one way;
  - a nonlinear height remap after generation (terraces, power curves), with an artist mask.
- **Stylized synthetic generators** in the training set are the only way to add a landform class that no body has.
- **Do not use Gaea 2 output as training data.** Its EULA (read 2026-11-13, sections 1.3.1 and 1.3.4) prohibits AI
  training without written consent from QuadSpinner, and prohibits use to develop a tool that competes with it. Build
  the generators from our own code (`NoiseGraph`, the PlanetLab erosion steps), and read the license of each
  third-party tool before its output goes into the corpus.
