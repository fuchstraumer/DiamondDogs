# Continuum research: the collision seam and sharp coasts (Opus, 2026-12-06)

Input for the next round. Not a decision.

## 1. What the seam is (measured in the G0b oblique peninsula run)

Across the seam at 50, 70 and 90 My, the velocity is smooth (no jump), and the whole region is in compression
(`div v` from -0.015 to -0.002 /My). Nothing pulls the seam apart, and nothing bends down. The seam is the two
original thin coastal ramps, carried inside the crust as a permanent scar:

- The only thickening law is `dT/dt = -T div v`. Uniform compression multiplies `T` everywhere by the same factor.
  A trough at 73% of its neighbours stays at 73%, and its absolute depth grows as the region thickens (32 vs 44 km at
  50 My).
- The GPE term pushes thick crust toward the trough, but the sheet is stiff (`L_c = 2500 km`). It resists
  flow at the 100-300 km scale of the seam, so the seam relaxes very slowly.
- In the head-on case, convergence is strong and the trough closes in ~100 My. In the oblique case, convergence is
  ~5x weaker at the seam, so it never closes.
- Coastal smearing (trap K8) makes the ramps wider, so the scar is wider. A sharper limiter makes the scar narrower
  and sharper, not absent (superbee and MC frames, 2026-12-06).

The author's read ("both fronts bow down instead of piling up") is right about the look. The mechanism is not
bending: the thin margins are preserved as material, and no law piles them up.

## 2. The missing physics: thin sheets do not model the suture itself

Thin-sheet models approximate large-scale lithospheric deformation well. Comparisons with 3-D models find that
buckling and lower-crustal flow, which thin sheets ignore, dominate within a few hundred km of the collision zone.
Underthrusting (one margin going under the other and stacking) also needs layered or 3-D models. Our seam is exactly
that few-hundred-km zone. Thus the gap is a known limit of the model class, not a bug in our code.

Two physical candidates, each one law:

1. **Lower-crustal channel flow** (Clark and Royden 2000, "Topographic ooze"; Clark, Bush and Royden 2005). Weak
   lower crust flows down lateral pressure gradients and equalizes crustal thickness. Depth-integrated, it is a
   conservative, nonlinear diffusion of `T`: `dT/dt = div( kappa(T) grad(h) )`, `h` = elevation from `T`. `kappa`
   is ~ `rho g H_c^3 / (12 mu)` (channel thickness `H_c`, viscosity `mu`; they used ~15 km and ~1e18 Pa s). It acts
   only where the crust is thick and hot, so it fills seams between thick crust and leaves coasts alone. It also gives
   Tibet-like gentle plateau margins. It is in km and My, so it does not depend on the resolution.
2. **Suture stacking (underthrusting).** Where two crustal bodies converge with a trough between them, move crust
   from the lower plate's margin onto the suture. This is closer to the real process but is a rule, not a
   continuum law, and it needs a polarity choice. Avoid it unless channel flow is not sufficient.

Recommendation: channel flow first. It is a physical law with published parameters, it is one equation, and it
does not reintroduce discrete decisions.

## 3. Sharp coasts without pixelation

- **THINC** (Tangent of Hyperbola for INterface Capturing; Xiao, Shyue and others). The flux across a face integrates
  a tanh profile instead of a limited slope. It needs no geometric reconstruction and is called the simplest
  interface-capturing scheme, with accuracy comparable to PLIC-VOF. It keeps an interface sharp over 1-2 cells
  without superbee's terracing. Variants exist for unstructured grids (THINC/QQ), which matters for HEALPix. Known
  issue: oscillations near steep gradients. The fix is a per-cell choice between THINC and MUSCL. Fit for us: apply
  THINC to a continent indicator (or to `T` near the coast only) and MUSCL (MC) inside the continents.
- **Markers.** GPU marker-in-cell codes exist and scale (Pyroclast, 2026). But one 2026 study finds that marker
  advection dominates runtime (up to 77%) at the densities needed for sharp surfaces, and recommends markers only on
  the interface. Markers stay the plan for traits (lithology, age), not for the coast.

Recommendation: THINC for the coast, MC inside. That is one numerical change, separate from the channel-flow law.

## 4. Proposed order (one change per round)

1. Channel flow (physics). Run the G0b scenes and look at the seam.
2. THINC + MC (numerics). Run the same scenes and look at the coasts.

Channel flow first, because the seam is the author's main visual concern, and because channel flow might also hide
part of the smearing.

## Sources

- [Clark and Royden 2000, Topographic ooze (Geology)](https://basin.earth.ncu.edu.tw/Course/SeminarII/abstract2014_1/2014.10.02_Sun,%20Yuan-Cheng/Topographic%20ooze%20building%20the%20eastern%20margin%20fo%20Tibet%20by%20low%20crustal%20flow.pdf)
- [Clark, Bush and Royden 2005, dynamic topography (MIT)](https://thales.mit.edu/bush/wp-content/uploads/2012/10/Dynamic_topography.pdf)
- [Royden et al. 1997, Science](https://geoscience-prey.sydney.edu.au/Teaching/Geos-3003/geos3003papers/RoydenScience98.pdf)
- [Thin-sheet vs 3-D collision comparison (Lechmann et al.)](https://www.geosciences.uni-mainz.de/files/2018/12/lshmk14.pdf)
- [Houseman-style thin sheet, GJI](https://academic.oup.com/gji/article/70/2/295/557795)
- [Thin sheet numerical modelling of continental collision (VU)](https://research.vu.nl/en/publications/thin-sheet-numerical-modelling-of-continental-collision/)
- [Shyue and Xiao 2014, THINC (JCP)](https://www.math.ntu.edu.tw/~shyue/mypapers/jcp2014_THINC.pdf)
- [THINC/QQ and hybrid THINC-MUSCL (arXiv 2603.04270)](https://arxiv.org/html/2603.04270v1)
- [Algebraic sharp interface advection (arXiv 2410.16754)](https://arxiv.org/pdf/2410.16754)
- [Pyroclast GPU marker-in-cell (arXiv 2603.14040)](https://arxiv.org/html/2603.14040v1)
- [Interface markers vs marker-in-cell cost (GMD 2026)](https://gmd.copernicus.org/articles/19/8877/2026/)
