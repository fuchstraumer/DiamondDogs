# Ocean Fidelity Survey

Date: 2026-10-26. Written for the DiamondDogs ocean (FFT cascades). The text follows ASD-STE100 rules.

## 1. Scope and how to read this document

The survey covers five goals, in the order the author gave them:

1. Reduce visible tiling, above all at fine wavelengths.
2. Reproduce nonlinear wave shape, wave groups and spatial variation of the sea.
3. Add localized wind gusts that make "cat's paw" ripples.
4. Improve large breaking swells.
5. Lower the update rate of large cascades, with interpolation between updates.

Each claim carries a tag:

- **[S]** The claim comes from a source. A link follows. Links with the label "ref" point to a DocParse file in `results/ocean/`. These files hold the equations. Links with a URL point to a source that DocParse did not convert.
- **[D]** The claim is derived by the survey author from [S] facts. No source states it. Check it before you rely on it.
- **[U]** The claim comes from a search result or a secondary source. The survey author did not read the primary text.

### 1.1 The current pipeline (read from the code)

The survey author read `applications/OceanFft/simulation/OceanSimulation.hpp`. No code changed. The facts:

1. Five cascades with length scales 1024, 238, 55.4, 12.9 and 3.0 m.
2. Per frame: tick pass, IFFT rows, IFFT columns, resolve pass, then the mip chain of each output (`pyramid::MipGenerator`).
3. The outputs are two `rgba16f` 2D arrays, `Displacement` and `Derivatives`, with one layer per cascade and a full mip chain.
4. The task statement gives 512 x 512 texels per cascade.

From these facts, one cascade layer of one map takes 512 x 512 x 8 bytes x 4/3 = about 2.7 MiB with mips. One cascade needs about 5.3 MiB for two maps **[D]**.

### 1.2 Source status

| Source | Status |
| :--- | :--- |
| Jeschke and Wojtan 2017, Jeschke et al. 2018, Jeschke et al. 2020, Elfouhaily et al. 1997, Bruneton et al. 2010, Mikkelsen 2022, Lutz et al. 2023, Xue et al. 2025, Wang et al. 2026 | Read in full or in the relevant parts. Converted. |
| Lutz et al. 2024 (aperiodic ocean) | Not open access. The ACM page returned HTTP 403. Only a web summary was read. Converted as a summary file. |
| Horvath 2015 | Not open access (ACM). Not read. The survey uses its abstract and the use of its Equation 32 in Jeschke et al. 2018 **[U]**. |
| Canabal et al. 2016 | Open copy exists at the CSIC repository. The server returned an access-denied page. Not read. The survey uses its abstract and numbers from Wang et al. 2026 **[U]**. |
| Schreck et al. 2019, Jeschke and Wojtan 2023, Algis et al. 2025, Donatini et al. 2024 | Downloaded. Skimmed. One paragraph each in Section 8. |

The request named a paper "Water Surface Packets" (2018). No paper with this title exists in the sources found. The two nearest papers are "Water Wave Packets" (2017) and "Water Surface Wavelets" (2018). Both are in the library.

---

## 2. Goal 1: reduce visible tiling at fine wavelengths

### 2.1 Facts about the current repetition

1. The FFT map is periodic. The finest cascade repeats every 3.0 m on the water. Blending Perlin noise into the map hides the repeat poorly or distorts the waves **[S]** ([Lutz 2024 summary](file:///C:/SoftwareDev/DocParse/results/ocean/Lutz2024_Aperiodic_Ocean_Tiling_and_Blending.md)).
2. Splitting the spectrum into several cascades removes visible repetition because the periods differ. Dupuy and Bruneton used n = 4 cascades. The period of the sum is the least common multiple of the tile sizes **[S]** ([Dupuy 2012](file:///C:/SoftwareDev/DocParse/results/Dupuy2012_Ocean_Whitecaps.md)). Each single cascade still repeats at its own period.
3. The five cascades of DiamondDogs follow this approach.

### 2.2 Candidates

| Technique | Source | What it needs | Cost in the source | Fit |
| :--- | :--- | :--- | :--- | :--- |
| Randomized hex tiling and blending of the FFT maps, with a variance-preserving blend | [Lutz 2024 summary](file:///C:/SoftwareDev/DocParse/results/ocean/Lutz2024_Aperiodic_Ocean_Tiling_and_Blending.md), [Mikkelsen 2022](file:///C:/SoftwareDev/DocParse/results/ocean/Mikkelsen2022_Practical_Hex_Tiling.md), [Lutz 2023](file:///C:/SoftwareDev/DocParse/results/ocean/Lutz2023_Autocovariance_Preserving_Tilings.md) | Shader change only. 3 fetches per map per tiled cascade. No new pass. A hash and the hex lattice code. | Lutz 2024: "about the same" memory and GPU time as Perlin blending, and cheaper than several IFFTs **[S]**. No numbers in the summary. | Drop-in on the sample step. Applies to displacement and derivative maps. |
| Two-fetch "dual" tiling | [Lutz 2023](file:///C:/SoftwareDev/DocParse/results/ocean/Lutz2023_Autocovariance_Preserving_Tilings.md) | Two tilings. Handle the vertex singularities. | 2 fetches in place of 3. | Drop-in variant. More visible repetition. |
| Autocovariance-aware offset sampler | [Lutz 2023](file:///C:/SoftwareDev/DocParse/results/ocean/Lutz2023_Autocovariance_Preserving_Tilings.md) | Precomputed pdf and mean maps per cascade. One extra fetch. | Not stated. | Drop-in. Helps the coarse cascades most. |
| Flow-map rotation of each hex tile | [Lutz 2024 summary](file:///C:/SoftwareDev/DocParse/results/ocean/Lutz2024_Aperiodic_Ocean_Tiling_and_Blending.md), [Mikkelsen 2022](file:///C:/SoftwareDev/DocParse/results/ocean/Mikkelsen2022_Practical_Hex_Tiling.md) | A flow-map texture. Rotate each displacement and slope sample by the tile angle. | Not stated. | Drop-in. Also serves Goal 2 (Section 3.3). |
| More cascades or larger FFT sizes | [Dupuy 2012](file:///C:/SoftwareDev/DocParse/results/Dupuy2012_Ocean_Whitecaps.md), [Donatini 2024 (Section 8)](#8-other-sources-read-for-this-survey) | One more IFFT chain per cascade. | Linear in cascade count. | Already used. Gives the least gain per cost now. |
| Wavelet or particle ocean in place of FFT | [Jeschke 2018](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2018_Water_Surface_Wavelets.md), [Jeschke 2017](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2017_Water_Wave_Packets.md) | Full replacement of the pipeline. | Wavelets: 12.7 ms on a GTX 1070 laptop for a 4 km domain **[S]**. | Replacement. Not recommended for this goal. |

### 2.3 Why tiling and blending suits the fine cascades **[D]**

1. A uniform random offset sampler loses the autocovariance of the exemplar at lags larger than one tile. The loss matters when the exemplar has correlations at those lags **[S]** ([Lutz 2023](file:///C:/SoftwareDev/DocParse/results/ocean/Lutz2023_Autocovariance_Preserving_Tilings.md)).
2. The 3.0 m cascade holds waves with wavelengths between 1.2 cm and 3 m. Its correlation length is a few wavelengths of its dominant waves. This length is much smaller than the 3.0 m tile for most of the band **[D]**. The autocovariance loss is small for this cascade.
3. Fine ocean waves are close to a Gaussian field. Linear blend weights with unit L2 norm keep the variance of a Gaussian field. Lutz 2023 states the unit L2 norm rule (Equation 3 and Section 4.4). It keeps the contrast in blended areas **[S]**.
4. Time evolution stays correct under a translation of the tile. A translation by a constant offset does not change the dispersion of each Fourier component. Each tile moves its waves at the right phase speed **[D]**. A check in a prototype can confirm this.

### 2.4 What the blend needs from the pipeline

1. Use a weight vector with unit L2 norm: $\mathbf{w}$ with $\|\mathbf{w}\|_2 = 1$. A normalized linear weight vector with $\sum w_i = 1$ lowers the wave height where tiles mix **[S]** ([Lutz 2023](file:///C:/SoftwareDev/DocParse/results/ocean/Lutz2023_Autocovariance_Preserving_Tilings.md)).
2. Blend the slope (derivative) maps and the displacement maps. A blend of derivatives equals a blend of the height maps because the derivative is linear **[S]** ([Mikkelsen 2022](file:///C:/SoftwareDev/DocParse/results/ocean/Mikkelsen2022_Practical_Hex_Tiling.md)). The weight gradient adds a small term to the true derivative of the blend. The effect is small for fine waves **[D]**. Jeschke et al. 2020 neglect a similar term and report no visible artifacts **[S]** ([Jeschke 2020](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2020_Boundary_Aware_Wave_Cages.md)).
3. Rotate each sampled displacement and slope vector with the rotation of its tile before the blend. The wind direction of the spectrum then differs per tile. This is correct only if the rotation is small or if the tile rotation is part of a flow map **[D]**.
4. Compute the Jacobian foam signal from the blended derivative maps. Do not blend the foam. The Jacobian is nonlinear in the derivatives **[D]**.
5. Use `SampleGrad`. A random offset breaks the screen-space derivatives **[S]** ([Mikkelsen 2022](file:///C:/SoftwareDev/DocParse/results/ocean/Mikkelsen2022_Practical_Hex_Tiling.md)).
6. The mip chain stays valid. Each tile reads the existing mips.

### 2.5 Cost estimate **[D]**

Per pixel, one tiled cascade needs 3 fetches for each of 2 maps, 6 in total. Two tiled cascades add 12 fetches. The current cost of these cascades is 2 fetches each. The extra is 8 fetches per pixel for two cascades. The vertex stage has the same factor if the tiling also applies to the vertex displacement. Measure it with the profiler scripts.

### 2.6 Recommendation

Apply hex tiling with variance-preserving blend to the two finest cascades (3.0 m and 12.9 m). Keep the three coarse cascades as they are. Reason: the fine cascades show the repetition, and their short correlation length hides the autocovariance loss. The cost is a shader change. See the ranked list in Section 10.

Risk: the Lutz 2024 paper is not open access. The survey did not verify how it handles time animation and the horizontal displacement. Get the paper before you commit to a final design.

---

## 3. Goal 2: nonlinear wave shape, wave groups, spatial variation

### 3.1 Nonlinear wave shape (sharp crests, flat troughs)

**What the pipeline has.** Choppy displacement. A Gerstner (trochoid) wave is an exact solution of the Euler equations in deep water **[S]** ([Bruneton 2010](file:///C:/SoftwareDev/DocParse/results/ocean/Bruneton2010_Realtime_Ocean_Lighting.md)). A sum of Gerstner or Biesel waves can have unbounded height when all waves interfere constructively. It can fold over itself if the horizontal amplitude is too large **[S]** ([Jeschke 2020](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2020_Boundary_Aware_Wave_Cages.md)). A 2026 paper separates this geometric sharpening from true dynamic nonlinearity **[S]** ([Wang 2026](file:///C:/SoftwareDev/DocParse/results/ocean/Wang2026_Hamiltonian_Nonlinear_Waves_HOS.md)).

| Technique | Source | What it needs | Cost | Fit |
| :--- | :--- | :--- | :--- | :--- |
| Soft clamp of the displacement vector: $\boldsymbol\eta_n = \frac{\boldsymbol\eta}{\|\boldsymbol\eta\|}\tanh(s\|\boldsymbol\eta\|)$ | [Jeschke 2020](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2020_Boundary_Aware_Wave_Cages.md), Equation 2 | A vertex-stage change. Uses the paper's $s = 0.5$ as a start value. The paper's clamp has a unit sphere and scales with a cage radius. | Negligible. | Drop-in. Bounds the height. Does not remove fold-over. |
| Second-order bound waves. No graphics source found. | Oceanography only. [Forristall 2000](https://data-ww3.ifremer.fr/BIB/Forristall_JPO2000.pdf) shows that second-order theory captures much of the crest nonlinearity in observed seas **[U]**. | A pair-interaction sum in the tick pass. | A full pair sum has $O(N_k^2)$ terms. For $512^2$ components this is about $7 \times 10^{10}$ pairs **[D]**. Not usable per frame. | Not drop-in. |
| Self-interaction harmonic only (Stokes term) | Textbook Stokes theory. Not in the library. | A gather step in the tick pass. Bin $q$ reads bin $q/2$. The second harmonic of a deep-water wave $a\cos\theta$ is $\tfrac{1}{2}ka^2\cos 2\theta$ **[D]**. | One extra gather per tick. No extra IFFT. | Drop-in on the tick pass. Covers narrow swell. It misses cross-interactions in broad seas **[D]**. |
| High-Order Spectral (HOS) time-domain solver | [Wang 2026](file:///C:/SoftwareDev/DocParse/results/ocean/Wang2026_Hamiltonian_Nonlinear_Waves_HOS.md) | A state $(\eta,\psi)$ per cascade, kept over frames. Several FFTs per step. | 6.35 ms (order 2) and 13.5 ms (order 3) per step for the 20 m tank test on a 128 x 128 grid, on an RTX 4090. The authors say it could be optimized further **[S]**. | Replacement of the tick plus IFFT. Not recommended at runtime now. |

**What HOS provides.** HOS reproduces crest sharpening, trough flattening, and amplitude-dependent wave speed. It matched the analytical second-order Stokes wave in the paper's tests **[S]**. The solver has these limits **[S]**: it is unstable near breaking at $\varepsilon = 1$, it cannot represent overturning, and its domain cannot extend without limit like a Tessendorf ocean. Each cascade in DiamondDogs is a separate periodic domain. HOS within one cascade does not model the interaction between cascades **[D]**.

**Recommendation.** Do not build a runtime HOS. Use HOS (a CPU reference) only to measure the error of the choppy model on a swell test case. This answers the question "how far is the choppy displacement from true nonlinear waves for our spectra". The self-interaction harmonic is a cheap experiment. Compare it with the HOS reference before any further work **[D]**.

### 3.2 Wave groups

1. A linear FFT sea with random phases has wave groups by statistics. A narrow spectrum gives longer groups. Horvath's "swell" parameter changes the directional spreading so that waves elongate into parallel wave trains **[U]** (abstract of Horvath 2015, in the search result at [dl.acm.org/doi/10.1145/2791261.2791267](https://dl.acm.org/doi/10.1145/2791261.2791267)).
2. In deep water the group speed is half the phase speed **[S]** ([Jeschke 2017](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2017_Water_Wave_Packets.md)).
3. Because each cascade repeats, its groups repeat. This is another form of tiling **[D]**.
4. The wavelet formulation makes the wave group an explicit variable. The amplitude $A(\mathbf{x},\mathbf{k},t)$ advects at the group speed **[S]** ([Jeschke 2018](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2018_Water_Surface_Wavelets.md)).

**Candidate experiment [D].** Multiply a cascade by a slow envelope field $E(\mathbf{x},t)$. Advect $E$ at the group velocity of the cascade's peak wavenumber. Renormalize so that the mean square of $E$ is 1. This is not from a source. It follows the group-speed rule of the wavelet paper. The multiplication spreads the spectrum in $k$ by about the inverse of the envelope scale. Test it against the spectrum before use.

**Recommendation.** Do nothing structural for groups now. The tiling work (Goal 1) changes group repetition for the fine cascades. For the coarse cascades, the envelope experiment is a low-cost test.

### 3.3 Spatial variation of the sea

| Technique | Source | What it needs | Cost | Fit |
| :--- | :--- | :--- | :--- | :--- |
| Vary the input spectrum with the position of the viewer and with time. One synthesis spectrum is active at any time. | [Donatini 2024](https://www.vliz.be/imisdocs/publications/80/394980.pdf), Section 4.1.8 **[U]** (skimmed) | A runtime map from an input spectrum to the synthesis spectrum. Interpolation of several input spectra. | Very low. | Drop-in on the tick pass. The whole domain shows one sea. It is a Lagrangian trick. |
| Flow map for the wave direction | [Lutz 2024 summary](file:///C:/SoftwareDev/DocParse/results/ocean/Lutz2024_Aperiodic_Ocean_Tiling_and_Blending.md) | A flow-map texture. The hex-tiling shader from Goal 1. | Small, on top of Goal 1. | Hybrid with Goal 1. |
| Amplitude mask per cascade in world space | Survey author | A mask texture or noise function. One multiply. | Negligible. | Drop-in. See Goal 3. |
| Two spectra with the same phases, blended in world space | Survey author **[D]** | Two spectrum sets per cascade, one IFFT chain per set if the sets use different phases. | One more chain per blended cascade. | Hybrid. The linear blend of two fields with the same phases equals one field with the blended spectrum. A single amplitude mask gives the same result **[D]**. |
| Spatially varying amplitude $A(\mathbf{x},\mathbf{k},t)$ | [Jeschke 2018](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2018_Water_Surface_Wavelets.md) | A 4D grid. The paper uses 4096 x 4096 x 16 samples. Advection and diffusion passes. A profile buffer. A tessellated mesh with evaluation of the height. | 12.7 ms per frame on a GTX 1070 laptop for the 4 km scene. 51% for the update and 25% for the height evaluation **[S]**. | Replacement. It handles wind that varies in space. It cannot reach the phase coherence that FFT gives. |
| Local wave-particle patches inside a global FFT | [Xue 2025](file:///C:/SoftwareDev/DocParse/results/ocean/Xue2025_Hybrid_Ocean_Wave_Particle_FFT.md) | A patch around each object. Frequency-bucket particle sampling. A blend with smooth weights. | 86 fps at 100 x 100 m and 512 x 512 on an RTX 4080 in Unity **[S]**. | Hybrid. It serves wakes. It does not model a sea that varies in space. The authors say ripples do not feed back to the FFT field **[S]**. |

**Recommendation.** Start with the flow map and the amplitude mask. Both are cheap and fit the tiling shader. Treat the wavelet ocean as a research track. The wavelet method has a real model of waves that vary in space. Its cost and its loss of phase coherence at low resolution make it a poor fit as a replacement **[S]**.

---

## 4. Goal 3: localized wind gusts and cat's paw ripples

### 4.1 What the sources say

1. No graphics paper in the sources found models gust ripples. The survey found only oceanography.
2. A cat's paw is a patch of capillary waves caused by a gust. Natural wind is gusty and patchy. Waves appear where the local wind exceeds a critical speed. The whole surface roughens when all the minima pass it **[U]** (abstract of Heiler and Kahma, EGU 2015, [EGU2015-13180](https://opac.geologie.ac.at/ais312/dokumente/EGU/EGU2015-13180.pdf)).
3. A tank study found the inception of wind waves at a friction velocity $u_* \approx 2$ cm/s **[U]** (Kahma and Donelan 1988, JFM, found by search: [Cambridge page](https://resolve.cambridge.org/core/journals/journal-of-fluid-mechanics/article/abs/laboratory-study-of-the-minimum-wind-speed-for-wind-wave-generation/5F01923AE2E69E5162CFDA18D4233EF6)). A later tank study found a threshold for gravity-capillary growth that depends on $u_*$ and not on fetch **[U]** (Donelan and Plant 2009, [JGR](https://data-ww3.ifremer.fr/BIB/Donelan_Plant_JGR2009.pdf)).
4. Cat's paws are bursts of strong turbulent stress with quiet intervals between them **[U]** (Dorman 1971 thesis, from the same search). The gust field is intermittent. A smooth noise field is a poor model.
5. The short-wave level of the unified spectrum depends on $u_*/c_m$ through $\alpha_m$ (Equation 44) **[S]** ([Elfouhaily 1997](file:///C:/SoftwareDev/DocParse/results/ocean/Elfouhaily1997_Unified_Directional_Spectrum.md)).
6. The shading model of Bruneton et al. supports local changes of the sea state. The paper shows a calm area with its own Sun glint **[S]** ([Bruneton 2010](file:///C:/SoftwareDev/DocParse/results/ocean/Bruneton2010_Realtime_Ocean_Lighting.md)).

### 4.2 A threshold in the unified spectrum **[D]**

Equation 44 of Elfouhaily gives $\alpha_m = 10^{-2}\,[1 + \ln(u_*/c_m)]$ for $u_* < c_m$ with $c_m = 0.23$ m/s. This is zero at $u_* = c_m/e \approx 0.085$ m/s. Below this value the formula is negative. A shader that uses it needs $\max(\alpha_m, 0)$. The threshold sits at light wind, which is the regime of cat's paws. For $u_* = 0.2$ and $0.3$ m/s, $\alpha_m$ is $8.6 \times 10^{-3}$ and $1.8 \times 10^{-2}$. The amplitude ratio is $\sqrt{2.09} \approx 1.45$. The change in amplitude from Equation 44 alone is mild. The sudden appearance of a patch needs the inception threshold from the tank studies **[D]**.

### 4.3 Candidates

| Technique | Source | What it needs | Cost | Fit |
| :--- | :--- | :--- | :--- | :--- |
| Gust mask $m(\mathbf{x},t) \in [0,1]$ that scales the fine cascades (3.0 m, 12.9 m). The mask has a threshold. | Survey author **[D]**, with the physics from 4.1 | A world-space gust field: advected, thresholded noise. A mask fetch or a noise evaluation. A multiply on displacement and derivatives of the fine cascades. | Negligible. No new IFFT. | Drop-in at the sample step. |
| Scale of the slope moments with $m^2$ in the filtered-normal path | Survey author **[D]**, from the LEAN idea in [Dupuy 2013](file:///C:/SoftwareDev/DocParse/results/Dupuy2013_LEADR_Mapping.md) | If the pipeline stores second moments per texel, scale them by $m^2$. A mask average must cover the pixel footprint when the footprint is larger than the gust. | One extra mask mip chain. | Drop-in. Needed so that distant patches keep the right roughness. |
| Spectrum amplitude from $\alpha_m(u_*)$ | [Elfouhaily 1997](file:///C:/SoftwareDev/DocParse/results/ocean/Elfouhaily1997_Unified_Directional_Spectrum.md) | The $u_*$ at each point. A threshold from the tank studies. | Same as the mask. | Use it to set the mask value from a physical gust speed. |
| Amplitude painting for the finest wavelets | [Jeschke 2018](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2018_Water_Surface_Wavelets.md) | The wavelet pipeline. | See Section 3.3. | Replacement. Too costly for this goal. |
| Local particle patches | [Xue 2025](file:///C:/SoftwareDev/DocParse/results/ocean/Xue2025_Hybrid_Ocean_Wave_Particle_FFT.md) | A wave-particle system. | See Section 3.3. | Hybrid. Not suited to wide patches. |

### 4.4 Recommendation

Build the gust mask on the two finest cascades. Use the Elfouhaily short-wave spectrum as the source for the level. Use the inception threshold from the tank studies for the cutoff. Advect the mask with the wind. Use a thresholded noise with long quiet gaps, not a smooth noise.

Reason: it costs almost nothing, it fits the sample step, and no graphics method exists to compare against. The look of a cat's paw comes from the slope variance, so the shading path needs the same mask. Test the shading with the filtered-normal path.

Open questions **[U]**: the typical size and speed of gust patches. No source read states them. Take them from observation or from the Heiler and Kahma paper, which the survey did not read.

---

## 5. Goal 4: large breaking swells

### 5.1 What the sources say

1. A height field cannot hold an overturning wave. The HOS paper states this for its own model **[S]** ([Wang 2026](file:///C:/SoftwareDev/DocParse/results/ocean/Wang2026_Hamiltonian_Nonlinear_Waves_HOS.md)). The wave packet and wavelet papers state the same limit for their methods **[S]** ([Jeschke 2017](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2017_Water_Wave_Packets.md), [Jeschke 2018](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2018_Water_Surface_Wavelets.md)).
2. The Jacobian of the horizontal displacement detects wave breaking. The criterion is $j < \epsilon$. Dupuy and Bruneton derive a closed-form whitecap coverage for the pixel footprint **[S]** ([Dupuy 2012](file:///C:/SoftwareDev/DocParse/results/Dupuy2012_Ocean_Whitecaps.md)). The pipeline has this.
3. Jeschke et al. 2020 add a particle system for spray and foam. It uses the geometry, velocity and acceleration of the surface, including the first and second time derivatives of the displacement. The paper gives few details in its main text. The details are in its supplement, which the survey did not read **[S]** ([Jeschke 2020](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2020_Boundary_Aware_Wave_Cages.md)). The paper gives the analytic derivatives that such an emitter needs **[S]**.
4. Deep-water waves break at a steepness near 7% of the wavelength ($a \le 0.07\lambda$). Jeschke and Wojtan use this as a decay rule **[S]** ([Jeschke 2017](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2017_Water_Wave_Packets.md), citing Dean and Dalrymple 1991).
5. Procedural breaker models exist. "A procedural model for interactive animation of breaking ocean waves" (Jeschke, Birkholz, Schmann, 2003) defines the plunging wave and its foam as functions of time and space **[U]** ([record](https://dspace.zcu.cz/items/4ca43331-3d76-49df-a43f-fe5f2a548b06)). A Gerstner-based overturning crest model (Huang, Wang, Xie, 2009) replaces the crest geometry with an overturning surface **[U]** ([record](https://pure.ecnu.edu.cn/en/publications/real-time-rendering-of-overturning-waves-based-on-gerstner-wave-m/)). Both appeared in a search. The survey did not read them.
6. Offline work couples a nonlinear boundary-element wave solver with a 3D fluid solver for ships, splashes and breaking on a vast ocean (Huang et al., ACM TOG 40(6), 2021). Wang et al. say the boundary-element method is more than 1000 times slower than their solver **[U]** (as cited in [Xue 2025](file:///C:/SoftwareDev/DocParse/results/ocean/Xue2025_Hybrid_Ocean_Wave_Particle_FFT.md) and in [Wang 2026](file:///C:/SoftwareDev/DocParse/results/ocean/Wang2026_Hamiltonian_Nonlinear_Waves_HOS.md)). It is not a real-time option.

### 5.2 Candidates

| Technique | Source | What it needs | Cost | Fit |
| :--- | :--- | :--- | :--- | :--- |
| Spray emitter on the GPU. Spawn from the Jacobian and the vertical acceleration of the FFT surface. | [Jeschke 2020](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2020_Boundary_Aware_Wave_Cages.md), [Dupuy 2012](file:///C:/SoftwareDev/DocParse/results/Dupuy2012_Ocean_Whitecaps.md) | A particle buffer and an emit pass. Time derivatives of the displacement: one more output or finite differences between frames. | Not stated in the sources. | Hybrid. Works with FFT. |
| Procedural breaker mesh at selected crests | Jeschke 2003 **[U]** | A crest detector. A mesh patch that replaces the surface near the crest. Blend at the patch border. | Not stated. | Hybrid. Needs research. |
| Swap to a particle or 3D fluid sim near the crest | Huang 2021 **[U]** | A full fluid solver. | Offline. | Not feasible. |
| Wave-steepness limit that decays the amplitude | [Jeschke 2017](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2017_Water_Wave_Packets.md) | A per-cascade amplitude cap near $a = 0.07\lambda$. | Negligible. | Drop-in on the spectrum. It limits unphysical steepness. |
| Soft clamp of the displacement | [Jeschke 2020](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2020_Boundary_Aware_Wave_Cages.md) | See Section 3.1. | Negligible. | Drop-in. |

### 5.3 Recommendation

Build a spray and foam emitter driven by the FFT surface (Jacobian, steepness, vertical acceleration). It is the only candidate in the sources that has a stated link to an FFT-like procedural wave model and a real-time cost on a 2020 laptop GPU. The main pass of that paper ran at 70 fps at 720p on an RTX 2080 Max-Q **[S]**, but the particle cost is not stated separately.

For the overturning lip of a large swell, no source gives a ready real-time method. The recommended research step is a procedural breaker mesh (Jeschke 2003 style). Read that paper first. Treat this as the highest-risk item of the five goals.

---

## 6. Goal 5: lower the update rate of large cascades

### 6.1 What the sources say

No source read addresses this. The wave packet and wavelet papers use time steps of the whole simulation. The FFT ocean is analytic in time. Each Fourier mode evolves as $e^{i\omega(k)t}$. The tick pass can evaluate any time $t$ without a time step **[D]**. The next sections derive the sampling limits. All numbers in this section are derived **[D]**.

### 6.2 Time bandwidth of each cascade

In deep water $\omega = \sqrt{gk}$. The highest wavenumber of a cascade of length $L$ with $N = 512$ is $k_{max} = \pi N / L$ (the Nyquist limit of the patch). The table gives the highest temporal frequency of a full-band cascade:

| Cascade length $L$ | $k_{max}$ (rad/m) | $\omega_{max}$ (rad/s) | $f_{max}$ (Hz) |
| :--- | :--- | :--- | :--- |
| 1024 m | 1.57 | 3.93 | 0.63 |
| 238 m | 6.76 | 8.14 | 1.30 |
| 55.4 m | 29.0 | 16.9 | 2.69 |
| 12.9 m | 124.7 | 35.0 | 5.57 |
| 3.0 m | 536 | 72.5 | 11.5 |

A real cascade covers a band below this limit. The spectrum cuts each cascade so that it does not overlap its neighbor. The true $f_{max}$ is lower. The values are an upper bound.

### 6.3 Interpolation error

Let $\Delta T$ be the interval between updates. Let $\omega$ be the highest frequency in the cascade. A cubic Hermite interpolation needs the value and the time derivative at both ends. Its maximum error for a sinusoid of unit amplitude is $(\omega\Delta T)^4 / 384$. A four-point cubic Lagrange interpolation needs four stored snapshots. Its error at the midpoint is $0.0234\,(\omega\Delta T)^4$.

For the 1024 m cascade with $\omega_{max} = 3.93$ rad/s and $\Delta T = 0.25$ s (4 updates per second), $\omega\Delta T = 0.98$. The Hermite error is 0.24% of the amplitude. The Lagrange error is 2.2%. Both numbers are for the highest wave in the band. The energy of the cascade lies at lower wavenumbers, so the real error is smaller.

For the 238 m cascade at 4 updates per second, $\omega\Delta T = 2.0$ at the band limit. The bound is poor (Hermite 4.4%, Lagrange 40%). Use 8 updates per second ($\omega\Delta T = 1.0$), or use the actual band limit of the cascade. Check with the real spectrum.

### 6.4 Options

| Option | What it needs | Cost | Fit |
| :--- | :--- | :--- | :--- |
| Four stored snapshots and a cubic Lagrange blend in the sample step | A ring buffer of 4 snapshots of the two maps. About 21 MiB per cascade (Section 1.1). A mip chain per snapshot, built at the update rate. | 4 fetches per map in place of 1. | Drop-in on the sample step. The IFFT, resolve and mip work of the cascade drops by the update ratio. |
| Two snapshots with value and derivative, cubic Hermite | A second IFFT output for the time derivative. Two snapshots of values plus two of derivatives use about the memory of four snapshots. | 4 fetches per map. Twice the IFFT work per update. | Needs a change in the resolve pass. The derivative of the spectrum is $i\omega\hat h$, so it is a second set of outputs. |
| Interpolate in a compute pass at the render rate, then build mips | A per-frame blend pass and a per-frame mip pass for the cascade. | The per-frame mip cost returns. | Removes the gain. Not recommended. |
| Update the large cascades on a rolling schedule across frames | Split the work so that one cascade updates per frame. | Smooth GPU load. | Combine with the first option. |

### 6.5 Interaction with other features **[D]**

1. Choppy displacement and Jacobian foam use the interpolated derivative maps. The interpolation is linear in the maps. The Jacobian of the interpolated maps is not the interpolation of Jacobians. The error stays small for the coarse cascades because their slopes are small.
2. Foam accumulation in time needs a per-frame update from the sum of all cascades. This is a separate pass and does not change.
3. The tiling blend (Goal 1) applies to the fine cascades. The temporal interpolation applies to the coarse cascades. The two do not conflict.

### 6.6 Recommendation

Apply temporal interpolation to the 1024 m and 238 m cascades. Use the four-snapshot Lagrange blend first, because it needs no change to the resolve pass. Start at 4 updates per second for the 1024 m cascade and 8 per second for the 238 m cascade. Measure the visual error against the full-rate result. The gain is bounded by the IFFT, resolve and mip cost of these two cascades. Measure that cost first with the profiler scripts.

---

## 7. Cross-cutting notes

1. **Spectrum.** The unified spectrum of Elfouhaily et al. covers long and short waves with one wave-age model. Its spreading function has a ratio that rises again for the shortest waves. This matters for the fine cascades and for Goal 3 **[S]** ([Elfouhaily 1997](file:///C:/SoftwareDev/DocParse/results/ocean/Elfouhaily1997_Unified_Directional_Spectrum.md)). It defines a wind-aligned sea only. Swell and cross seas are outside its scope. The swell parameter of Horvath is the tool for swell **[U]**.
2. **Shading of unresolved waves.** Bruneton et al. give a method for the slope variance of waves below the pixel, the Ross BRDF, an effective Fresnel fit and a filtered sky lookup. Dupuy 2013 (LEADR) is the normal-filtering method that DiamondDogs may already use **[S]** ([Bruneton 2010](file:///C:/SoftwareDev/DocParse/results/ocean/Bruneton2010_Realtime_Ocean_Lighting.md)).
3. **Cost of the fine cascade.** The 3.0 m cascade has the highest time bandwidth and the highest tiling visibility. It cannot use the temporal interpolation of Goal 5. It is the right target for Goals 1 and 3.

---

## 8. Other sources read for this survey

1. **Schreck, Hafner, Wojtan 2019, "Fundamental Solutions for Water Wave Animation"** (ACM TOG 38(4)). It derives a closed-form solution for circular ripples, and uses the method of fundamental solutions for waves around obstacles. A wavelet discretization handles moving obstacles. It targets raindrops and pebbles in an open ocean. It does not target spectral seas. Link: [ISTA record](https://research-explorer.ista.ac.at/record/6442). **[S]** from the abstract. Not converted.
2. **Jeschke and Wojtan 2023, "Generalizing Shallow Water Simulations with Dispersive Surface Waves"** (ACM TOG 42(4)). It splits each step into a bulk flow (shallow water equations) and surface waves (Airy theory). It targets wakes that reach a beach. It is for shallow water, not for the open ocean. Link: [ISTA record](https://research-explorer.ista.ac.at/record/14240). **[S]** from the abstract.
3. **Canabal et al. 2016, "Dispersion Kernels for Water Wave Simulation"** (ACM TOG 35(6)). It applies a dispersion kernel as a spatially variant filter. In the tests of Wang et al. it is the "Airy DK" baseline. It took 1.08 ms for the 128 x 128 deep-water test and gave a mean error of 0.0545 against 0.0328 for HOS order 2 **[S]** ([Wang 2026](file:///C:/SoftwareDev/DocParse/results/ocean/Wang2026_Hamiltonian_Nonlinear_Waves_HOS.md)). Link: [Pixar library page](https://graphics.pixar.com/library/DispersionKernels).
4. **Algis et al. 2025, "Arc Blanc: a real time ocean simulation framework"** (J. Computer Graphics Techniques 14(1)). It uses a JONSWAP spectrum with the swell parameter, choppy displacement per Tessendorf, and three cascades (L = 256, 16 and a third) after Dupuy and Bruneton. Its new parts are the fluid velocity at depth and the solid-to-fluid coupling. The paper reproduces the pipeline that DiamondDogs has. It adds no tiling or nonlinear method **[S]**. Link: [arXiv 2503.03326](https://arxiv.org/abs/2503.03326).
5. **Donatini et al. 2024, "Physically accurate real-time synthesis of ocean waves for maritime simulators"** (Applied Ocean Research 143). It maps spectra given in frequency and direction to the wavenumber spectra of a multi-band FFT at runtime. It checks physical accuracy by rebuilding the directional spectrum from synthesized time series. It states that multi-band synthesis reduces visual repetition. It states that position- and time-varying seas can be made by interpolating input spectra at the position of the viewer. One synthesis spectrum is active at any time **[S]** from Sections 2 and 4.1.8. Link: [VLIZ repository](https://www.vliz.be/imisdocs/publications/80/394980.pdf). Not converted.
6. **Wave Particles, Yuksel, House, Keyser 2007** (SIGGRAPH). The reference method for Lagrangian local waves. Jeschke and Wojtan state that it moves wave energy at the phase speed and not at the group speed, and that it has no dispersion **[S]** ([Jeschke 2017](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2017_Water_Wave_Packets.md)). The survey author did not get the PDF. Link: [SIGGRAPH history archive](https://history.siggraph.org/?p=115408).
7. **Crest, Bowles, Zimmermann, Noris, Wang, SIGGRAPH 2017** (Advances in Real-Time Rendering). An open source ocean framework named as an FFT ocean in Xue et al. **[U]**. Not read.
8. **Sea of Thieves, Ang et al., SIGGRAPH 2018 talk "The Technical Art of Sea of Thieves"**. The search summary states that the ocean uses the Tessendorf FFT method and a wave-peak mask from the choppy offsets for the water color **[U]**. Link: [PDF](https://history.siggraph.org/wp-content/uploads/2022/09/2018-Talks-Ang_The-Technical-Art-of-Sea-of-Thieves.pdf). Not read.
9. **"Ocean Rendering with Fast Fourier Transform for Real-Time Applications"** (WSCG 2025). A search result states that it combines several simulations of different sizes against tiling **[U]**. The server certificate check failed. Not read. Link: [WSCG PDF](http://wscg.zcu.cz/WSCG2025/papers/C59.pdf).
10. **Horvath 2015, "Empirical directional wave spectra for computer graphics"** (DigiPro 2015). It uses the TMA spectrum with a "swell" parameter **[U]**. DOI `10.1145/2791261.2791267`. The sources found show it as closed access.
11. **Darles et al. 2011, "A Survey of Ocean Simulation and Rendering Techniques in Computer Graphics"**. A general survey that Jeschke and Wojtan cite. Link: [arXiv 1109.6494](https://arxiv.org/pdf/1109.6494). Not read.

---

## 9. Sources that the survey could not get or verify

1. Lutz et al. 2024: paper closed (ACM HTTP 403). The summary is second-hand.
2. Horvath 2015: closed.
3. Canabal et al. 2016: repository blocked the request.
4. No source states how long cat's paw patches last or how large they are.
5. No graphics source for second-order bound waves. The Stokes self-term is textbook knowledge and the survey author did not check it against a primary source in this session. The pair sum and its cost are the survey author's estimate.
6. The existence of "Water Surface Packets" (2018) was not confirmed. See Section 1.2.
7. The claim of Section 2.3, point 4 (time evolution under a tile translation), is derived. It needs a test.
8. Section 6 is derived. No source gives a time-bandwidth analysis for FFT cascades.
9. Pan et al. (spectrum-guided wave particles) appears only in the reference list of Xue et al. It was not verified.

---

## 10. Ranked list: what to try first

| Rank | Try | Goal | Why this rank | Risk |
| :--- | :--- | :--- | :--- | :--- |
| 1 | Hex tiling with variance-preserving blend on the 3.0 m and 12.9 m cascades. Then the flow map. | 1 and 2 | Shader change only. The fine cascades show the repetition. The cost is about 8 extra fetches per pixel (derived). | The time behavior and the Jacobian are not checked by a source. Prototype first. Get the Lutz 2024 paper. |
| 2 | Gust mask on the two finest cascades with the Elfouhaily short-wave level and a threshold. Scale the slope moments with $m^2$. | 3 | Almost free. No competing method exists. | The look depends on gust size and speed. No source states them. |
| 3 | Temporal interpolation of the 1024 m and 238 m cascades. Four-snapshot cubic blend. 4 and 8 updates per second as a start. | 5 | Saves IFFT, resolve and mip work. The bound is derived and small. | The saving is bounded by the cost of two cascades. Measure it first. Memory is 21 MiB per cascade. |
| 4 | A CPU HOS reference to measure how far the choppy displacement is from true nonlinear waves. Test the Stokes self-term gather in the tick pass. | 2 | Shows whether the nonlinear shape is worth any work. No runtime cost. | The HOS paper gives no large-grid timings. The Stokes self-term is not source-checked. |
| 5 | Spray and foam emitter driven by the Jacobian, steepness and vertical acceleration. Add a steepness cap per cascade. | 4 | Real-time method with a stated link to procedural waves. Uses data the pipeline already has. | The particle cost is not stated. The overturning lip stays unsolved. |
| 6 | Position-dependent input spectra (Donatini style). | 2 | Cheap. Gives a different sea per area. | One sea at a time over the whole view. |
| 7 | Procedural breaker mesh for the largest swells. | 4 | Only route to an overturning lip. | Highest risk. No source read. |
| 8 | Wavelet amplitude field for a true spatially varying sea. | 2 and 3 | The only physical model of local wind in the sources. | Heavy. Lowers phase coherence. Replaces the pipeline. Research track only. |

---

## 11. Link index

DocParse files, all in `C:\SoftwareDev\DocParse\results\ocean\` unless noted:

- [Jeschke2017_Water_Wave_Packets.md](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2017_Water_Wave_Packets.md)
- [Jeschke2018_Water_Surface_Wavelets.md](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2018_Water_Surface_Wavelets.md)
- [Jeschke2020_Boundary_Aware_Wave_Cages.md](file:///C:/SoftwareDev/DocParse/results/ocean/Jeschke2020_Boundary_Aware_Wave_Cages.md)
- [Elfouhaily1997_Unified_Directional_Spectrum.md](file:///C:/SoftwareDev/DocParse/results/ocean/Elfouhaily1997_Unified_Directional_Spectrum.md)
- [Bruneton2010_Realtime_Ocean_Lighting.md](file:///C:/SoftwareDev/DocParse/results/ocean/Bruneton2010_Realtime_Ocean_Lighting.md)
- [Mikkelsen2022_Practical_Hex_Tiling.md](file:///C:/SoftwareDev/DocParse/results/ocean/Mikkelsen2022_Practical_Hex_Tiling.md)
- [Lutz2023_Autocovariance_Preserving_Tilings.md](file:///C:/SoftwareDev/DocParse/results/ocean/Lutz2023_Autocovariance_Preserving_Tilings.md)
- [Lutz2024_Aperiodic_Ocean_Tiling_and_Blending.md](file:///C:/SoftwareDev/DocParse/results/ocean/Lutz2024_Aperiodic_Ocean_Tiling_and_Blending.md)
- [Xue2025_Hybrid_Ocean_Wave_Particle_FFT.md](file:///C:/SoftwareDev/DocParse/results/ocean/Xue2025_Hybrid_Ocean_Wave_Particle_FFT.md)
- [Wang2026_Hamiltonian_Nonlinear_Waves_HOS.md](file:///C:/SoftwareDev/DocParse/results/ocean/Wang2026_Hamiltonian_Nonlinear_Waves_HOS.md)
- [Dupuy2012_Ocean_Whitecaps.md](file:///C:/SoftwareDev/DocParse/results/Dupuy2012_Ocean_Whitecaps.md)
- [Dupuy2013_LEADR_Mapping.md](file:///C:/SoftwareDev/DocParse/results/Dupuy2013_LEADR_Mapping.md)
- [INDEX.md](file:///C:/SoftwareDev/DocParse/results/ocean/INDEX.md)
