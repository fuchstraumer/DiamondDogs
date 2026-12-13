# Ocean spectrum plan: Elfouhaily, Bringer, bimodal spreading, cascade bands, capillary waves

Written 2026-11-03 by the research agent (read-only job: no repository file except this one was changed, nothing was
built or run). Every number below came from a Python script in
`C:\Users\fuchs\AppData\Local\Temp\claude\C--SoftwareDev-DiamondDogs\301aa7db-bfbb-410b-8de1-cdfe1de964a4\scratchpad\spectrum\`
(`spec2.py` energy tables, `casc.py` cascade layouts, `omega.py` half precision, `plot.py` makes
`spectrum_overview.png` in the same folder: B(k), Delta(k) and the spreading shapes).
Paper equations were read from page images, not from OCR text. Section 2 says what was and was not read.

## 1. Summary

1. The capillary term is already in the dispersion relation (`DispersionRelation` in `Spectra.slang`, used at init, with
   tanh depth). Half precision stores omega with 4.9e-4 relative error. That is harmless to the eye. See section 3.5.
2. Capillary waves are representable only at N = 512 (finest Nyquist 1.17 cm, 2.9 samples per 1.7 cm wave). At N = 256
   and 128 the 3 m cascade stops at 2.3 cm and 4.7 cm. The cascade cutoffs also do not depend on N today.
3. JONSWAP has a flat curvature spectrum B(k) = 0.0042 at every wind speed (fixed alpha). Elfouhaily has B(100) = 0.0025,
   0.0078 and 0.0125 at 5, 10 and 15 m/s. Above k = 100, Elfouhaily holds 0.73x, 2.6x and 4.1x the JONSWAP slope
   variance (mss 0.0052, 0.0183, 0.0294 against 0.0071) when JONSWAP has no fade. With the app default fade of 0.01 m,
   JONSWAP keeps mss 0.0005 there: 10x to 60x less.
4. Cascade bands from your three parameters: with N = 512, margin 2 to 4 and equal log bands, 4 cascades are
   infeasible (margin 4 needs band ratio 10.7, the range needs 14.2). 5 cascades work. 4 cascades work at N = 1024. That
   matches your memory of the old 4 x 1024 setup. At N = 256, 5 cascades fail too (max margin 2.55).
5. Elfouhaily's directional function is broad (cos^2 at best at the peak) and it is two-sided: as much energy goes
   against the wind as with it. It has no off-wind lobes. Do not use it alone for gravity waves.
6. "Bimodal integral": none needs a LUT. Wrapped-Gaussian or paired-lobe bimodal functions normalize exactly by
   periodicity. The only LUT today is the Donelan-Banner times swell one (256 x 256 R32F, 256 KB), and it stays.
7. Elfouhaily did not use radar data, and I found no Lake Superior data in it. Bringer et al. 2014 is the radar fit.
8. A richer spectrum costs nothing per frame. The spectrum runs at init and on `SetSpectrum` only.
9. Recommendation: stage 0 (cascade generator) first, then Elfouhaily omnidirectional S(k) with a one-sided
   Donelan-Banner or folded Elfouhaily direction, then Bringer. Keep JONSWAP as a selectable model.

## 2. Sources and provenance

| Source | Provenance | Used for |
|---|---|---|
| Elfouhaily, Chapron, Katsaros, Vandemark 1997, JGR 102(C7) 15781-15796, "A unified directional spectrum for long and short wind-driven waves" | `C:\SoftwareDev\DocParse\results\ocean\Elfouhaily1997_Unified_Directional_Spectrum.md` (summary) and `C:\SoftwareDev\DocParse\inputs\Elfouhaily1997_UnifiedDirectionalSpectrum.pdf` (scan). I read pages 8, 9 and 11 as images and checked Eq. 34, 37, 40, 41, 43, 44, 48, 49, 53, 54. Abstract: `https://archimer.ifremer.fr/doc/00091/20226` | Section 3.1 |
| Bringer, Chapron, Mouche, Guerin 2014, IEEE TGRS 52(1) 679-689, DOI 10.1109/TGRS.2013.2243459, "Revisiting the Short-Wave Spectrum of the Sea Surface in the Light of the Weighted Curvature Approximation" | Author copy `https://archimer.ifremer.fr/doc/00174/28562/28378.pdf`, saved locally, text extracted, page 8 read as an image (Eq. VI.34-VII.39) | 3.2 |
| Van Zutphen, Jonathan, Ewans 2008, OMAE2008-57481, "A generic method to model frequency-direction wave spectra for FPSO motions" | `https://www.lancaster.ac.uk/~jonathan/ZtpEA_Spectra08.pdf`, pages 2 and 3 read as images. It restates Ewans 1998 (Eq. 1.3-1.8). It is a secondary source | 3.3 |
| Ewans 1998, J. Phys. Oceanogr. 28(3) 495-512, "Observations of the directional spectrum of fetch-limited waves" | `C:\SoftwareDev\DocParse\inputs\Ewans1993_ObservationsOfDirectionalSpectrum.pdf`, converted to `C:\SoftwareDev\DocParse\results\ocean\Ewans1998_Observations_Of_Directional_Spectrum.md` (`pypdfium2` + page images 3, 4, 13, 14). Eq. 4.1, 4.2, 6.4, 6.5 verified. | 3.3 |
| Hwang, Wang, Rogers, Swift, Yungel, Krabill, "Bimodal directional propagation of wind-generated ocean surface waves" | arXiv `1906.07984` (an unpublished manuscript dated 14 Nov 2000, airborne lidar over the Gulf of Mexico). Abstract and Section 5.a read. I did not find the published JPO 2000 papers | 3.3 |
| Horvath 2015, DigiPro '15, "Empirical directional wave spectra for computer graphics"; plus cited only: Donelan, Hamilton, Hui 1985 (Phil. Trans. R. Soc. A 315); Banner 1990; Banner and Young 1994; Wang and Hwang 2001; Mitsuyasu et al. 1975; Hasselmann et al. 1980 | `C:\SoftwareDev\DocParse\inputs\Horvath_EmpiricalDirectionalWaveSpectra.pdf`, converted to `C:\SoftwareDev\DocParse\results\ocean\Horvath2015_Empirical_Directional_Wave_Spectra.md` (`pypdfium2`). | context, 3.3, 3.5 |
| Existing code | `Spectra.slang`, `InitSpectrum.slang`, `OceanFftCommon.slang`, `OceanFftStages.slang`, `ocean_fft_support.py`, `OceanFftConfig.yaml`, `OceanSimulation.cpp/.hpp`, `SeaState.cpp`, `OceanShading.slang` | sections 3.4-3.6 |

Credit: every formula in section 3 is the work of the named authors. I wrote no code. When code is written, derive it
from the equations and put the authors in the file header. I copied nothing from any repository.

## 3. Answers

### 3.1 Elfouhaily 1997 (Q1)

Symbols: k in rad/m, U10 wind at 10 m, g = 9.81, c(k) = sqrt((g/k)(1 + (k/k_m)^2)) (Eq. 24, with k_m = 370 rad/m),
c_m = 0.23 m/s (the minimum phase speed), u* friction velocity.

Omnidirectional spectrum, as the paper prints it:

- S(k) = k^-3 [B_l(k) + B_h(k)]  (Eq. 30). B = k^3 S is the curvature (saturation) spectrum.
- B_l = (1/2) alpha_p (c_p/c) F_p  (Eq. 31). alpha_p = 6e-3 sqrt(Omega)  (Eq. 34).
- F_p = L_PM J_p exp{ -(Omega/sqrt(10)) [ sqrt(k/k_p) - 1 ] }  (Eq. 32).
- L_PM = exp{ -(5/4)(k_p/k)^2 }  (Eq. 2). J_p = gamma^Gamma, Gamma = exp{ -(sqrt(k/k_p) - 1)^2 / (2 sigma^2) },
  sigma = 0.08 (1 + 4 Omega_c^-3)  (Eq. 3). gamma = 1.7 for 0.84 < Omega_c < 1, and 1.7 + 6 log10(Omega_c) for
  1 < Omega_c < 5.
- Omega = U10/c_p (inverse wave age). k_p = k_0 Omega_c^2 with k_0 = g/U10^2. c_p = c(k_p).
- Fetch to wave age (Eq. 37): Omega_c = 0.84 tanh{ (X/X_0)^0.4 }^-0.75, X = k_0 x (x is the fetch in m), X_0 = 2.2e4.
  Fully developed: 0.84. Eq. 38 gives the nondimensional Hs = 0.26 tanh{(X/X_0)^0.4}^1.25.
- B_h = (1/2) alpha_m (c_m/c) F_m  (Eq. 40). F_m = exp{ -(1/4) [k/k_m - 1]^2 }  (Eq. 41, as printed).
- alpha_m = 1e-2 (1 + ln(u*/c_m)) for u* < c_m, and 1e-2 (1 + 3 ln(u*/c_m)) for u* > c_m  (Eq. 44).
  The linear form is alpha_m = alpha_0 u*/c_m with alpha_0 = 1.4e-2 (Eq. 43).
- u* from U10: the paper uses a neutral drag law (Eq. 61; Garratt or Wu named). I used Wu (1980),
  Cd = 1e-3 (0.8 + 0.065 U10), as my own choice. u* = 0.17, 0.38, 0.63 m/s at 5, 10, 15 m/s.

**A problem with Eq. 41 as printed.** F_m has no L_PM J_p factor. B_h then goes as k^0.5 at small k, and S = k^-3 B_h
diverges as k^-2.5: the variance is infinite. I checked this in `spec2.py`. Common implementations multiply F_m by
L_PM J_p, and I did the same (the total mss at 10 m/s is then 0.0605 against the Cox and Munk value 0.054, which is
the paper's own check). I cannot cite a second primary source for that factor. Please compare with page 9 of the PDF
(the scan shows Eq. 41 without it). The DocParse summary copies Eq. 41 as printed, so it has the same gap.

Direction (Section 6, Eq. 45-59):

- Psi(k, phi) = k^-1 S(k) Phi(k, phi), the 2D spectrum in the k plane, so the per-mode variance is Psi dK^2.
- Phi(k, phi) = (1/2 pi) [1 + Delta(k) cos(2 phi)]  (Eq. 49). Delta = (Phi(0) - Phi(pi/2)) / (Phi(0) + Phi(pi/2))  (Eq. 48).
- Delta(k) = tanh{ a_0 + a_p (c/c_p)^2.5 + a_m (c_m/c)^2.5 }  (Eq. 57), a_0 = ln(2)/4, a_p = 4,
  a_m = 0.13 u*/c_m, c_m = 0.23  (Eq. 59).
- Values at U10 = 10 m/s (my script): Delta = 1.00 at k_p, 0.83 at 3 k_p, 0.38 at 10 k_p, 0.18 at k = 10, 0.26 at k = 100,
  0.37 at k = 370. Upwind to crosswind ratio (1 + Delta)/(1 - Delta) = 2.2 at 10 k_p and 1.5 at k = 10.

What it was fit to, from the paper's abstract and conclusion: "Radar data are purposefully excluded", and "no radar data
have been included in elaborating this model". Long waves: JONSWAP form, plus the Donelan et al. (1985) wave-age
results, with the new fetch law (Eq. 37) compared with Hasselmann 1973 (JONSWAP), Kahma 1981, Donelan 1985, Dobson 1989
and Young 1994. Short waves: the tank and field slope data of Jahne and Riemer (1990) and Hara et al. (1994) for alpha_m.
Mean-square slope: Cox and Munk (1954), clean and slick. Checks: drag coefficients against HEXOS.
**Your memory differs.** Elfouhaily does not use radar. I found no Lake Superior data in the paper (searched the scan
text for Superior, Ontario, Lake). The Great Lakes data I can link to it is Donelan et al. 1985 (Lake Ontario, as I
know it from the literature; not read here). Radar is in Bringer 2014 and in other work that adapts Elfouhaily.

### 3.2 Bringer et al. 2014 (Q2)

- Paper: A. Bringer, B. Chapron, A. Mouche, C.-A. Guerin, IEEE Trans. Geosci. Remote Sens. 52(1), 679-689 (2014),
  DOI 10.1109/TGRS.2013.2243459. I am confident of the identification (title, journal and author list agree in three
  sources, and I read the text).
- It changes the **short-wave omnidirectional curvature spectrum** only, for k >= k_1 with k_1 about 2 pi/1.6 rad/m.
  Directional spreading is "left for further research". Long waves stay Elfouhaily. Your memory is right.
- Data: C, Ku and Ka band radar NRCS (TRMM, STORM, SRA, NSCAT, ASAR), with the non-Gaussian Weighted Curvature
  Approximation as the scattering model, plus optical mss constraints (Cox and Munk total and slick mss, laser slope
  data). It is a mean spectrum over sea states at a given wind speed. It is fit for U10 = 5 to 15 m/s only.
- Result: a dip ("excavation") in curvature at decimeter to meter scales (20 cm to 2 m), a peak at k_3 = 308 rad/m
  (Elfouhaily: 363 to 370), and a steeper viscous cutoff above it. The total and slick mss stay within about 5 percent
  of Cox and Munk, except about 15 percent high at low wind.
- Form (Eq. VI.36, VI.37). Curvature B_sw(k) for k >= k_1:
  - k_1 <= k <= k_2: B = B_lw(k_1) exp{ -g_1 [log10(k/k_1)]^2 }
  - k_2 <= k <= k_3: B = C exp{ -g_2 [log10(k/k_3)]^2 }
  - k >= k_3: B = C exp{ -g_3 [ (k/k_3)^2 - 1 ] }
  - k_2 is the crossing of the two branches. k_3 = 308. u = U10 in m/s.
  - g_1 = 6.1e-2 u - 3.3e-2
  - g_2 = -1.314e-4 u^5 + 7.036e-3 u^4 - 1.468e-1 u^3 + 1.4741 u^2 - 6.9122 u + 12.162
  - g_3 = 1.5378e-4 u^5 - 7.1804e-3 u^4 + 1.2835e-1 u^3 - 1.095 u^2 + 4.4721 u - 5.52
  - C = -8.6e-6 u^3 + 3e-4 u^2 - 1.6e-3 u + 5.1e-3
  - The paper also gives a kurtosis fit gamma(u), which a renderer does not need.
  - Values from my script: at 10 m/s g_1 = 0.577, g_2 = 0.87, g_3 = 1.625, C = 0.0105, k_2 = 24 rad/m.
- **What I could not settle.** B_lw(k_1) is "the long-wave curvature spectrum at k_1" (Eq. VI.34 names B_E). I used the
  full Elfouhaily B(k_1). Eq. VI.35, the paper's own copy of Elfouhaily, has a typo in the scan. Check my reading of
  the g_3 branch against page 8 of the PDF before relying on it.
- Numbers (k from 100 to 536 rad/m, `spec2.py`): Bringer mss 0.0047, 0.0132, 0.0243 at 5, 10, 15 m/s against Elfouhaily
  0.0052, 0.0183, 0.0294. The curvature at k = 500 is 0.0003 to 0.0013 (Elfouhaily: 0.003 to 0.019). So Bringer makes
  the capillary band much weaker. The 1.7 cm waves would then carry little energy at any wind speed.

### 3.3 Bimodal spreading (Q3)

Where bimodality appears:

- Wind seas are bimodal for components shorter than the peak (k > k_p, f > f_p), in mature seas. Hwang et al. call it
  the "first kind", made by nonlinear wave-wave interaction. Sources: Banner and Young 1994, Young et al. 1995, Ewans
  1998, Hwang et al. 2000, Wang and Hwang 2001 (as cited in the arXiv manuscript). Swell is mostly unimodal (Ewans 2002).
- Young seas at the peak can also have two lobes at oblique angles (the "second kind", resonant propagation, Phillips
  1957). The lobe separation shrinks with fetch. This gives the cross-hatched look. Source: the arXiv manuscript.
- I could not find an exact k/k_p where the dip starts. For two equal Gaussian lobes of width sigma, a dip exists when the
  lobe separation is larger than 2 sigma. Ewans's own fit (below) is the place to read it off, once it is verified.
- In deep water k/k_p = (f/f_p)^2.

Models, and what is closed form:

| Model | Form | Normalization |
|---|---|---|
| Longuet-Higgins 1963 / Mitsuyasu 1975 | G(s) cos^(2s)(phi/2), s = 11.5 (c/U10)^2.5 | Closed form with Gamma functions. The code fits it with polynomials (`Q(s)` in the support script) |
| Donelan, Hamilton, Hui 1985 | sech^2(beta phi), beta from omega/omega_p (the piecewise fit in `DonelanBannerBeta`, taken from Horvath's summary as the code comments say) | Over the real line: 2/beta, closed form. Over [-pi, pi] truncated: 2 tanh(beta pi)/beta. The code comment in `Spectra.slang` says this |
| Banner 1990 | A sech^2 fit to Banner's peak-region data. Same family as Donelan | same |
| Apel 1994 | Delta^A = tanh{0.173 + 6.168 (k_p/k)^1.3} (Eq. 55 of Elfouhaily) | closed form (first harmonic) |
| Elfouhaily 1997 | (1/2 pi)[1 + Delta cos 2 phi] | Closed form, exact |
| Ewans 1998 | Two wrapped Gaussians at the wind direction plus or minus half the separation (Eq. 1.3 of van Zutphen) | Exact by construction (each Gaussian integrates to 1 on the circle) |
| Hwang et al. 2000 | Descriptive (lidar maps). I have not read a parametric form | n/a |

Ewans 1998, verified from the original JPO paper (`Ewans1998_Observations_Of_Directional_Spectrum.md`, page 13 Eq. 6.4 and 6.5, page 3 Eq. 4.1). Angles $\Delta\theta$ and $\sigma$ in Eq. 6.4-6.5 are in degrees (convert to radians before Eq. 4.1):

- $H(f, \theta) = \frac{1}{\sqrt{8\pi}\,\sigma(f)} \sum_{k=-\infty}^{\infty} \left\{ \exp\!\left[-\frac{(\theta - \theta_{m1} - 2\pi k)^2}{2\sigma(f)^2}\right] + \exp\!\left[-\frac{(\theta - \theta_{m2} - 2\pi k)^2}{2\sigma(f)^2}\right] \right\}$  (Eq. 4.1)
- $\theta_{m1,2} = \bar\theta \mp \Delta\theta(f)/2$
- $\Delta\theta(f) = 14.93^\circ$ for $f < f_p$, and $\exp\!\left[5.453 - 2.750\,(f/f_p)^{-1}\right]^\circ$ for $f \ge f_p$  (Eq. 6.4). Note the $(f/f_p)^{-1}$ exponent that van Zutphen et al. misprinted as $+1$: at $f = f_p$, $\Delta\theta = \exp(5.453 - 2.750) = \exp(2.703) = 14.924^\circ$ (continuous), and $\Delta\theta$ increases monotonically with $f/f_p$ ($59.0^\circ$ at $2 f_p$, $93.3^\circ$ at $3 f_p$, asymptote $233.5^\circ$).
- $\sigma(f) = 11.38^\circ + 5.357^\circ\,(f/f_p)^{-7.929}$ for $f < f_p$, and $32.13^\circ - 15.39^\circ\,(f/f_p)^{-2}$ for $f \ge f_p$  (Eq. 6.5). Continuous at $f = f_p$ ($16.74^\circ$). The negative exponent $-7.929$ below $f_p$ is as printed in Ewans (it matches the steep rise in Figure 15b below $f_p$; clamp $\sigma \le 180^\circ$ for $f \ll f_p$).
- Where the bimodal dip starts: $\Delta\theta(f) > 2\sigma(f)$ occurs at $f/f_p > 1.88$ ($k/k_p > 3.53$ in deep water). Ewans notes the distribution becomes visibly bimodal in shape for $f/f_p > 2$ ($k/k_p > 4$).
- Site: Maui-A platform, west coast of New Zealand, 110 m water depth, 200 km fetch-limited southeast winds. WAVEC heave-pitch-roll buoy data.

**Which integral needs a LUT? None of the bimodal ones.** Three facts, all derived by me from Fourier orthogonality and
periodicity:

1. Any normalized periodic lobe g(phi) shifted by plus or minus delta and averaged, (1/2)[g(phi - delta) + g(phi + delta)],
   still integrates to 1. The shift cannot change an integral over a full period. So the existing Q(s) for cos^(2s)
   lobes stays valid for a two-lobe version. Wrapped Gaussians need no Q at all.
2. Sech^2 with wrap: the sum over k of sech^2(beta (phi - 2 pi k)) integrates to exactly 2/beta over one period. This
   needs no table. The present DB LUT exists because of the extra cos^(2s) swell factor and the cut at plus or minus pi.
   A bimodal Donelan-Banner (two sech^2 lobes) is closed form, and so is its norm.
3. Odd harmonics integrate to zero. For Elfouhaily's Phi, a factor (1 + eps cos(phi)) with 0 <= eps <= 1 keeps the
   normalization at exactly 1 (cos phi, cos 3 phi, and cos 2 phi cos phi all integrate to zero over the circle). With
   eps = 1 the upwind side is empty. This makes Elfouhaily one-sided without a table.

The LUT you remember is probably the one you already have (the Donelan-Banner one, "Q(beta, s)", with the sech^2 times
cos^(2s) integral). The code comment in `Spectra.slang` (lines 220-225) and `make_card_donelan_math.py` both say it.
If a future model multiplies a bimodal pair by the swell factor, the integral over theta of [lobe pair] x cos^(2s)
needs a table. Size estimate, if ever needed: axes (beta, s, separation delta). 64 x 64 x 32 R32F = 512 KB (a 3D
texture). The present table is 256 x 256 R32F = 256 KB (`donnelan_banner_spreading: resolution 256` in the YAML).
It is read once per mode at init, so it costs nothing per frame.

**Elfouhaily's weaknesses, and the fix** (this is my reading of its equations; the paper does not say these things):

- Broad peak: Delta = 1 at k_p means Phi = cos^2(phi)/pi. Its half-power half-width is 45 degrees. Donelan-Banner at the
  peak (beta = 2.28) has a half-power half-width of about 22 degrees (the author's own plot script uses 22).
- Two-sided: Phi(phi) = Phi(phi + pi). The paper needs this (a centrosymmetric covariance). In a time-evolving height field
  it means half of each mode's energy travels against the wind. Fold it with the odd-harmonic factor above, or use
  Phi_one = (1/pi)[1 + Delta cos 2 phi] for |phi| < pi/2, zero elsewhere (also normalized exactly, because cos 2 phi
  integrates to zero over the half circle; it has a step at plus or minus 90 degrees when Delta < 1).
- No off-wind lobes. A single cos(2 phi) harmonic cannot make them. Use the Ewans-style pair for k > k_p.
- Delta is wind-aligned only (the paper says so). Swell and cross seas stay in the existing swell path.
- Hybrid recommendation: Donelan-Banner or a bimodal pair for k < about 10 k_p, blending to Elfouhaily's Delta for the
  short waves, where Delta grows again (0.37 at k = 370, U10 = 10 m/s). This is what the paper argues is physical.
  The blend point is look-dev.

### 3.4 Cascade bands, with numbers (Q4)

Present layout (`MakeCascadeParameters`, `OceanSimulation.cpp` line 276): L = 1024, 238, 55.4, 12.9, 3.0 m.
Cascade i takes k from 6 x (2 pi / L_i) (cascade 0: from 1e-4) to 6 x (2 pi / L_(i+1)). The last cascade has no top cut.
So `k_SamplesPerWavelength = 6` is your `min_waves_per_cascade`. It is misnamed. Your margin factor does not exist in
the code at all. The layout also does not depend on N.

| Cascade | L (m) | k band (rad/m) | Nyquist k, N = 512 | Nyquist wavelength, N = 512 / 256 / 128 | Margin Nyquist / band top, N = 512 / 256 / 128 |
|---|---|---|---|---|---|
| 0 | 1024 | 1e-4 to 0.158 | 1.6 | 4.0 m / 8.0 m / 16 m | 9.9 / 5.0 / 2.5 |
| 1 | 238 | 0.158 to 0.68 | 6.8 | 0.93 m / 1.86 m / 3.7 m | 9.9 / 5.0 / 2.5 |
| 2 | 55.4 | 0.68 to 2.92 | 29.0 | 0.22 m / 0.43 m / 0.87 m | 9.9 / 5.0 / 2.5 |
| 3 | 12.9 | 2.92 to 12.6 | 124.7 | 5.0 cm / 10 cm / 20 cm | 9.9 / 5.0 / 2.5 |
| 4 | 3.0 | 12.6 to open | 536 | 1.17 cm / 2.3 cm / 4.7 cm | none: Nyquist / 370 = 1.45 / 0.72 / 0.36 |

Is capillary content (lambda < 1.7 cm, k > 370) representable today?

- N = 512: only barely. Nyquist wavelength is 1.17 cm, so a 1.7 cm wave has 2.9 samples. The finest cascade reaches
  k = 536 along an axis (up to 758 in the corners). The top edge of the capillary-gravity band is covered. The shortest
  waves (under 1.2 cm) are not. The cut at 1.7 cm in your YAML ("surface tension takes over entirely") needs only
  2.9 samples per wave, and no margin.
- N = 256 and N = 128: no. The finest cascade stops at k = 268 and k = 134. Wavelengths of 2.3 cm and 4.7 cm.
- Also, the default `FadeLength` is 0.01 m (`OceanSimulation.hpp` line 47): exp(-(0.01 k)^2) = 0.37 at k = 100 and 1e-6 at
  k = 370. `SeaState` sets FadeLength = 0.1 (1 - RippleDetail) m, which is 0 only at RippleDetail = 1. At 0.1 m the
  spectrum is dead above k = 30. So the fade, not the cascade, removes capillary detail in most presets.

Energy above k = 100 (U10 = 5, 10, 15 m/s). JONSWAP as in the shader (alpha = 0.076 chi^-0.22 with chi = 2.17e4,
fully developed, deep water, gamma = 3.3 has no effect that high). Elfouhaily with Omega_c = 0.84 and L_PM J_p on B_h.
"var" is the elevation variance in m^2 (rms in mm), "mss" is the slope variance, "msc" the curvature variance in m^-2.
The upper limit is k = 536 (the finest Nyquist at N = 512). With the upper limit at 1e5 rad/m the numbers are in the
last columns.

| U10 | Model | var (rms) k 100-536 | mss 100-536 | msc 100-536 | mss to 1e5 | msc to 1e5 |
|---|---|---|---|---|---|---|
| 5 | JONSWAP, fade 0 | 2.0e-7 (0.45 mm) | 0.0071 | 586 | 0.0292 | 2.1e7 |
| 5 | JONSWAP, fade 0.01 m | 3.1e-8 (0.18 mm) | 0.0005 | 8 | 0.0005 | 8 |
| 5 | Elfouhaily | 1.4e-7 (0.37 mm) | 0.0052 | 452 | 0.0069 | 1693 |
| 5 | Bringer (my reading) | 1.6e-7 (0.40 mm) | 0.0047 | 255 | 0.0047 | 260 |
| 10 | JONSWAP, fade 0 | 2.0e-7 (0.45 mm) | 0.0071 | 586 | 0.0292 | 2.1e7 |
| 10 | JONSWAP, fade 0.01 m | 3.1e-8 (0.18 mm) | 0.0005 | 8 | 0.0005 | 8 |
| 10 | Elfouhaily | 4.6e-7 (0.68 mm) | 0.0183 | 1646 | 0.0249 | 6205 |
| 10 | Bringer (my reading) | 4.4e-7 (0.66 mm) | 0.0132 | 725 | 0.0133 | 737 |
| 15 | JONSWAP, fade 0 | 2.0e-7 (0.45 mm) | 0.0071 | 586 | 0.0292 | 2.1e7 |
| 15 | JONSWAP, fade 0.01 m | 3.1e-8 (0.18 mm) | 0.0005 | 8 | 0.0005 | 8 |
| 15 | Elfouhaily | 7.4e-7 (0.86 mm) | 0.0294 | 2642 | 0.0399 | 9958 |
| 15 | Bringer (my reading) | 8.0e-7 (0.89 mm) | 0.0243 | 1341 | 0.0243 | 1362 |

What the table says:

- JONSWAP rows do not change with wind speed. At fixed fetch (fully developed), the tail is alpha g^2 / (2 omega^5 ...) =
  (alpha/2) k^-3, with alpha set by fetch only. So B = 0.0042 flat. In the app, alpha changes with fetch and wind
  through chi, but the tail never depends on wind speed at a fixed chi. Real seas have a wind-dependent short-wave level.
  This is the fidelity gain of Elfouhaily.
- At 5 m/s Elfouhaily is lower than JONSWAP (0.73x mss). At 10 and 15 m/s it is 2.6x and 4.1x higher.
- Total mss (all k), as a check on my implementation: Elfouhaily 0.032, 0.061, 0.085 at 5, 10, 15 m/s. Cox and Munk
  (0.003 + 5.12e-3 U): 0.029, 0.054, 0.080. JONSWAP at fade 0: 0.054, 0.059, 0.063 (it is too high at 5 m/s and
  too low at 15 m/s, and only reaches these values because its k^-3 tail is cut by nothing).
- Rendering sees slopes (normals) from this band. The elevation rms of the whole k > 100 band is under 1 mm. It cannot
  show as displacement. See the render check below.

Log-scale layout from your parameters. Interpretation (state it, then check it with you):

- `wavelength` [0.017, 700] m is the whole band: 1.7 cm (k = 370, the crossover) to 700 m. Ratio 41 176.
- `num_wave_cascades_max` is n. The bands are equal in log(wavelength): edge_j = 700 x (0.017/700)^(j/n).
- `min_waves_per_cascade` W = 6: the longest wave of a band (lambda_long) must fit W times in the patch: L >= W lambda_long.
  This is the rule the current code already uses. Cascade 0 is the exception: it needs only L >= 700 m (one wave).
- `margin_factor` [2, 4]: Nyquist wavenumber at least m times the band's top wavenumber: pi N / L >= m x 2 pi / lambda_short.
  So L <= N lambda_short / (2 m). "min" 2 is for the outermost (coarsest) cascade and "max" 4 for the innermost. Between
  them m varies linearly with the cascade index. (Your YAML says exactly this. The alternative reading, that
  the margin scales L or the band, would give a different but similar table.)
- L_j is the geometric mean of the window [W lambda_long, N lambda_short/(2 m)] (equal slack on both sides). If the window
  is empty, the layout is infeasible. The generator stops with an error and prints the largest feasible margin.
- Feasibility rule: the band ratio lambda_long / lambda_short must be at most N / (2 W m).

N = 512, 5 cascades (feasible). The patch lengths are my result; the band edges follow from the log rule.

| Cascade | lambda band (m) | k band (rad/m) | margin | L window (m) | L chosen (m) |
|---|---|---|---|---|---|
| 0 | 700 to 83.6 | 0.009 to 0.075 | 2.0 | 700 to 10 700 | 2737 |
| 1 | 83.6 to 9.98 | 0.075 to 0.63 | 2.5 | 502 to 1022 | 716 |
| 2 | 9.98 to 1.19 | 0.63 to 5.27 | 3.0 | 59.9 to 101.7 | 78.1 |
| 3 | 1.19 to 0.142 | 5.27 to 44.1 | 3.5 | 7.15 to 10.4 | 8.63 |
| 4 | 0.142 to 0.017 | 44.1 to 369.6 | 4.0 | 0.854 to 1.088 | 0.964 |

Cascade 0 at 2737 m is much longer than the 1024 m now. Take L_0 = max(L_0, 1.5 x 700) = 1050 m (any L above the window
floor is allowed, and a smaller patch repeats less far away; the lower margin 2 only needs L <= 10 700). In the generator I
would clamp the coarsest L to [700, 1.5 x 700] and report it.

N = 1024, 4 cascades (feasible): band edges 700, 49.1, 3.45, 0.242, 0.017 m, margins 2, 2.67, 3.33, 4,
L windows [700, 12 580], [295, 662], [20.7, 37.2], [1.45, 2.18], and chosen L = 2967, 442, 27.7, 1.78 m. This looks like
the old 4 x 1024 setup you remember (the handbook says it was 4 x 1024 before 5 x 512).

N = 512, 4 cascades: infeasible. Cascade 2 (margin 3.33) window [20.7, 18.6] m. Cascade 3 (margin 4) window
[1.45, 1.09] m. Largest uniform margin for equal log bands: N / (2 W r) with r = 14.24: 3.0.

| N | n = 4 largest uniform margin | n = 5 largest uniform margin |
|---|---|---|
| 1024 | 5.99 | 10.19 |
| 512 | 3.00 | 5.10 |
| 256 | 1.50 | 2.55 |

So N = 256 fails with [2, 4] at any n up to 5. Two ways out: lower the margins for small N (the generator picks the
largest feasible margin and warns), or stop at lambda_min = 2 x Nyquist (the finest cascade then ends above 1.7 cm).
An alternative band rule, "fill from the finest": make each band as wide as the margin allows, ratio N / (2 W m),
starting at 1.7 cm. At N = 512 that needs 4 cascades with patch lengths 1.09, 13.9, 223 and 4754 m (the margin steps
4, 3.33, 2.67, 2), and at N = 256 it needs 6 cascades. It is a good check on the feasibility rule, and it is not
equal-log.

The generator must write one table per `fft_resolution` value (128, 256, 512), because the best L depends on N. The
YAML says `num_wave_cascades_max: 4`, but the engine runs 5 (`k_CascadeCount`, `IFFT_NUM_WAVE_CASCADES`,
`OCEAN_CASCADE_COUNT`). The first two are `constexpr` and shader constants and must stay equal. I propose 5 in the YAML.

Do small capillary waves survive rendering? (60 degrees horizontal FOV, 2560 px, `casc.py`)

- Pixel angle = 2 tan(30 degrees)/2560 = 4.5e-4 rad. A wave is resolved at 2 pixels per wavelength.
- Looking straight down, a 1 cm wave goes sub-pixel at 11 m; a 1.7 cm wave at 19 m. At a grazing view the footprint
  is stretched by 1/sin(elevation). Footprint along the view = rho r^2 / h, so the limit is r = sqrt(lambda h / (2 rho)):
  for 1 cm waves 4.7 m (camera 2 m high), 15 m (20 m high), 33 m (100 m high). If 60 degrees is the vertical FOV
  (91.5 degrees horizontal), those distances are 1.4x to 1.8x smaller.
- Mip filter: the finest cascade has 0.59 cm texels (3 m / 512). Mip 0 ends at 13 m (across the view), mip 1 at 26 m.
  The mip chain is made by `pyramid::MipGenerator` (averages). Averaging a 1 cm wave over a texel footprint cancels
  its displacement and its slope. So the displacement from capillary waves is gone beyond about 10 m, and the
  slope too. The shader recovers part of the slope energy: `SampleSurfaceAndWhitecaps` (`OceanShading.slang` lines 24-93)
  adds `unresolvedVariance` to the roughness (`SigmaSq`, with a base of 0.005). That variance is made from the
  already filtered slopes, so the energy removed by the mip average is not stored. A real LEADR (Dupuy 2013) stores
  the second moment per texel. Not now.
- Vertex spacing: the grid is 384 vertices per 256 m tile: 0.67 m. Capillary waves are never geometry. They are normals
  (glints) only, in a radius of about 5 to 20 m. The 3 m cascade also fades at 15 patch lengths (45 m).
- Consequence: Elfouhaily's or Bringer's extra short-wave mss shows as a sparkle and a roughness change within about
  20 m of the camera, and as a different SigmaSq base further away. A change in the mss above k = 100 will mostly change the
  sun glitter width. Test it with the camera low (2 to 10 m) and the sun specular on.

### 3.5 Capillary dispersion (Q5)

- It is already there. `DispersionRelation` and `DispersionRelationWithDerivative` (`Spectra.slang` lines 86-111) compute
  omega^2 = (g k + (sigma/rho) k^3) tanh(min(k h, 10)), with sigma/rho = 0.074e-3 (`OceanFftCommon.slang` line 11). This is
  exactly your formula. The derivative d omega / d k in the code is correct (I checked the algebra).
- Where it is evaluated: `SpectrumInitCS` calls it at `InitSpectrum.slang` line 143 and writes `WaveData[linearIndex] = half(omega)`
  (line 196). The tick (`TickSpectrumElement`, `OceanFftStages.slang` line 31) reads `float(WaveData[...])` and
  computes `ComplexExp(omega * time)` in float.
- Depth: not deep-water only. Depth = SpectrumParams.Depth (default 50 m). The tanh is clamped at k h = 10, with a
  relative omega error of 2e-9. The Kitaigorodskii depth factor on the JONSWAP amplitude is a separate item.
- Capillary share of omega: +3.7 percent at k = 100, +43 percent at 370, +70 percent at 500, +78 percent at 536.
  The code's sigma/rho gives k_m = 364 rad/m, and Elfouhaily uses 370 (a 2 percent difference, not important).
- Half precision (`omega.py`). Half has 11 significant bits. For omega in [64, 128) the spacing is 1/16, so the error is
  up to 0.031 rad/s. For the finest cascade (k above 12.6) the largest error is 0.0625 rad/s (relative 4.8e-4). Phase
  error: k = 100: 0.72 rad after 60 s; k = 370: 1.2 rad; k = 500: 1.5 rad; the worst mode at 3.75 rad. The same in float: 2e-4
  rad or less. All 255 axis modes stay distinct in half (no collapse).
  - Effect: each mode's speed is wrong by up to 0.05 percent. The sea keeps the right statistics, and k and -k use the same
    stored omega, so the conjugate symmetry holds. You will not see it. It matters only when you compare against the
    double precision reference (a test with a tolerance below about 0.05 percent in speed or 1 rad phase at 60 s).
  - float: adds 2 bytes per element: 10 to 12 bytes per element in the tick (+20 percent), 2.6 MB more per frame at 5 x 512^2.
    The tick is DRAM bound (handbook section 4), so expect up to a 10 to 20 percent tick cost if you do it. I did not measure.
  - Alternative that costs no bytes: rebuild omega in the tick from k (one sqrt for deep water: omega = sqrt(k (g + s k^2)))
    and a depth uniform. This trades ALU for bytes, and the tick has spare ALU. It needs a profile first. Your rule: take
    free performance, report real numbers.
  - A separate precision limit: the phase `omega * time` in float. float spacing at omega t is 4.9e-4 rad at 60 s, 0.03 rad at
    1 hour, 1 rad at 1 day (at omega = 129). A long-running demo needs the CPU to wrap the time per mode, or to send
    time in double split into two floats. Not urgent.
- Verdict: keep half for now. Switch only if the dispersion test needs it.

### 3.6 Cost (Q6)

- Confirmed. `SpectrumInitCS` and `SpectrumConjugateCS` run in `RecordInitialize` (`OceanSimulation.cpp` line 725) once at
  creation and once after each `SetSpectrum` (`OceanScene.cpp` lines 2931, 3678, 3722). The per-frame chain is the tick, the IFFT
  and the resolve. WaveData holds omega only. The Donelan-Banner LUT is read by the init pass only.
- A richer spectrum adds about 20 transcendental operations per thread at init (some pow, exp, log, tanh). At 1.3 M threads
  (5 x 512^2) that is a few tens of microseconds on a 4080. I did not measure it. It matters only while she drags a
  slider (the init runs again at each change), and dragging runs init on every changed frame.
- A new LUT costs no per-frame time. It is a texture read at init. None is needed (section 3.3).
- A per-frame cost does appear with these changes: float omega (+20 percent tick bytes), and a changed cascade layout that makes
  the finest cascade patch shorter (the shading fetches a different mip footprint, same number of fetches).

## 4. Staged plan

Rules for every stage: keep JONSWAP and the three current spreading modes working. Add the new model as a selection. Both
presets, `OceanFftTest` bit-identical fused/unfused, validation clean, the author stages the work herself, no commit.
Each stage adds a UI selector (OceanUi.cpp line 1408 has the 3-way spreading selector now) and a scene command
(`SceneCommands.cpp`, table at lines 33-79), so she can A/B by toggle, with `dt 0.016`, `pause on` and a fixed
`NoiseSeed` (same seed means the same phases, so only the spectrum differs).

| Stage | Who | What changes | Files | What you will see | A/B |
|---|---|---|---|---|---|
| 0. Cascade generator | Agent: port work (the code was yours, lost; the rules are in section 3.4). Look-dev: the margin and band choices | Add the band algorithm to `ocean_fft_support.py`. It reads the YAML keys that already exist. It writes `OceanFftCascades.hpp/.cpp` (one table per FFT size: L_j and the cutoffs). `MakeCascadeParameters` takes cutoffs from the table. Set `num_wave_cascades_max: 5`. The old fixed layout stays as "legacy". Add a `SetCascades` call (the layout is read only at `Create` today) | `assets/scripts/ocean_fft_support.py`, `assets/scripts/OceanFftConfig.yaml`, `applications/OceanFft/CMakeLists.txt` (generated file list), `simulation/OceanSimulation.cpp/.hpp`, `OceanScene.cpp` (layout selector, `UpdateView` reads LengthScales already), `OceanUi.cpp`, `SceneCommands.cpp`; tests: `OceanFftTest` | Finer finest patch (0.96 m, not 3 m). The finest cascade gets a Nyquist margin of 4 over k = 370 (1.45 today). The inner cascades lose margin (2 to 3.5, from 9.9), so their bands get wider. Cascade 4 now carries k from 44 to 370 only. Foam weights per cascade (1, 1, 1, 0.7, 0.35) may need re-tuning, since the finest cascade is smaller. Tiling of the 3 m cascade (the handbook says it made most of the speckle) changes | UI "Cascade layout: legacy / log bands", command `layout legacy\|log`. Needs a simulation rebuild or `SetCascades`. Check the generator by a unit test: for each N, margin and waves-per-cascade hold, or the build fails |
| 1. Elfouhaily S(k) | Agent: port (formulas in 3.1). Author: look-dev (u* law, fade, scale) | `SpectrumModel` selector in `SpectrumParameters` (std140: add a uint and the Elfouhaily parameters Omega_c, k_p, alpha_m, c_p). `Spectra.slang` gets `ElfouhailyB(k, ...)`. `InitSpectrum.slang` uses S(k)/k x Phi directly (no `dOmegaUnit`) when the model is Elfouhaily. `SeaState.cpp` gets the CPU variance integral so the Hs readout and `SwellScale` still work. Apply the Kitaigorodskii depth factor to B_l only | `Spectra.slang`, `InitSpectrum.slang`, `OceanFftCommon.slang`, `OceanSimulation.hpp/.cpp` (the offsets list at lines 343-368), `SeaState.cpp/.hpp`, `OceanUi.cpp`, `SceneCommands.cpp`, `OceanFftTest` | Wind-dependent short waves: smoother at 5 m/s, much rougher at 10 and 15 m/s. Larger sun glitter width. Peak sharper (gamma depends on Omega_c) | Selector "Spectrum: JONSWAP / Elfouhaily", command `spectrum jonswap\|elfouhaily`. Test: CPU variance equals the integral of the GPU h0 spectrum, and Hs at 10 m/s is 2.6 m (the paper's fully developed value is about 2.4 to 2.6) |
| 2. Direction | Agent: port. Author: look-dev (the blend point, the one-sidedness) | New spread modes: "Elfouhaily one-sided" (Eq. 57 with the (1 + eps cos phi) fold), and "Donelan-Banner to Elfouhaily hybrid" with a blend over k/k_p (smoothstep in log k). Swell path unchanged | `Spectra.slang` (3 functions), `InitSpectrum.slang`, `OceanUi.cpp` (the 3-way selector becomes 5-way), `SceneCommands.cpp` | The Elfouhaily look: wide gravity-wave fans (compare with the narrow DB shards in your plot script) with short waves aligned again | The existing spread selector. No new LUT |
| 3. Bringer short waves | Agent: port, after you check the g_3 reading in 3.2. Author: look-dev | For k >= k_1 use B_sw (Eq. VI.36-37). Clamp U10 to [5, 15] for the polynomials (outside, hold the end values). Needs a CPU copy for the variance readout | `Spectra.slang`, `SeaState.cpp`, `OceanUi.cpp` | The decimeter dip (less energy at 20 cm to 2 m), and a sharp drop above k = 400. Fewer glints than Elfouhaily | Selector entry "Elfouhaily + Bringer short waves" |
| 4. Bimodal option | Look-dev heavy. Agent writes the functions, you steer | A "bimodal" spread mode: two lobes at plus or minus delta(k/k_p), wrapped Gaussian or two cos^(2s) lobes (normalization: section 3.3, no LUT). Start with delta = 0 below k_p and grow to a UI value above. Do not use Ewans's constants until the original paper is checked | `Spectra.slang`, `InitSpectrum.slang`, `OceanUi.cpp` (delta, width) | Cross-hatched chop on mid-size waves, instead of straight crests | Spread selector, and a delta slider that goes to 0 (which equals the unimodal model) |
| 5. Omega precision | Agent: port, after a profile | Float WaveData, or recompute omega in the tick, whichever the profile prefers | `OceanSimulation.cpp` (buffer), `OceanFftStages.slang`, `InitSpectrum.slang` | Nothing visible. A tighter dispersion test | `--unfused` plus `OceanFftTest` double precision tolerance |

Order. Stage 0 first: without it, N = 512 puts the 1.7 cm capillary peak at 2.9 samples per wave, and N < 512 cannot
hold it at all. Stages 1 and 2 give the largest look change. Stage 3 is optional and depends on how Stage 1 looks to you.
Stage 4 is the experiment you asked about. Stage 5 waits for a reason.

A note on the shading: the shading is yours (handbook section 2). The only shading-adjacent change is the unresolved slope
variance base (`baseVariance = 0.005` in `OceanShading.slang` line 91). A spectrum with more short-wave mss than JONSWAP
may want that base lower. I did not touch it, and I would not without your word.

## 5. Open questions (recommendation first)

1. **Cascade count and the YAML.** Set `num_wave_cascades_max: 5`. At N = 512 this is the only feasible count for margins [2, 4]; 4 cascades
   need N = 1024. Question: do you want N = 1024 back as an option (the shaders and `MAX_IFFT_SIZE` allow it)?
2. **Margin reading.** Recommend: margin = Nyquist wavenumber over the band's top wavenumber, 2 for the outermost cascade and 4
   for the innermost. Is that what you meant? If you meant something else (for example a factor on L), say it, and I will
   redo the table.
3. **Small N.** Recommend: for N < 512, lower the margin until feasible (largest feasible margin, with a warning). The
   alternative is a hard error.
4. **Wind drag law for u*.** Recommend Wu (1980), `Cd = 1e-3 (0.8 + 0.065 U10)`, as in my script. It sets alpha_m, which
   sets the short-wave level. A different drag law shifts the short-wave energy by tens of percent. Her call: the paper
   names Garratt and Wu. The only wind source for u* is the Beaufort wind in `SeaState`.
5. **Eq. 41 factor.** Recommend L_PM J_p on B_h (without it S is not integrable). Please check the scan, or ask the author
   of the DocParse summary to add this note. I could not find a second primary source.
6. **Spreading default.** Recommend the hybrid (Donelan-Banner below about 10 k_p, Elfouhaily's Delta above, one-sided).
   Elfouhaily alone gives a very broad sea at the peak, and its two-sided form puts half of the energy against the wind.
7. **Bringer.** Recommend adding it as stage 3 only after you see stage 1 at 10 and 15 m/s. Its valid range is 5 to 15 m/s.
8. **Ewans 1998.** The original is behind a 403 for me. Can you fetch `Ewans_JPO1998.pdf` (or the Lancaster/IFREMER copy) and
   drop it into `../DocParse/inputs/`? Then stage 4 can use verified constants. Without it, stage 4 uses a free delta slider only.
9. **Float omega.** Recommend not now. The half error is 0.05 percent in speed. Do it when a test needs it, after a profile.
10. **Lake Superior.** If your memory comes from a particular paper, tell me which, and I will look for it. I could not tie it to
    Elfouhaily 1997. The Great Lakes data I know of in this area is Lake Ontario (Donelan et al. 1985, which Elfouhaily cites).

## 6. What I could not verify

- Horvath 2015 (not available to me).
- Ewans 1998 original: not read. The constants in 3.3 come from a secondary source and fail two internal checks.
- Hwang et al. 2000 and Wang and Hwang 2001 (published versions): not read. I read an unpublished arXiv manuscript.
- Elfouhaily Eq. 41 (the L_PM J_p factor) and the u* drag law: my choices, flagged above.
- Bringer: the B_lw(k_1) definition and the g_3 branch form are read from a scan of the page. Check them.
- The k/k_p at which bimodality starts: no number found in the sources I could read.
- No GPU number in this document was measured. The cost remarks are estimates.
