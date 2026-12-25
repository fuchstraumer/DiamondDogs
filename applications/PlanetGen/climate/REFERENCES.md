# Climate references

This file credits the published work that the climate model is built on. It is a list of credit, not
documentation: `README.md` explains the model. It covers `climate/`, `climate_gpu/` and the shaders in
`assets/shaders/compute/PlanetClimate`.

The equations and methods below are the work of these authors. The adaptation to any rocky planet on a nested HEALPix
sphere, and the errors in it, are ours.

Marks:

- A DOI comes from the paper library index. It is checked against the paper.
- † marks an entry that is not in the paper library. Its details come from memory and are not checked.
- An equation number comes from the paper library brief or from our design notes, which read the paper.

## Energy balance and insolation

- **North, G. R., Cahalan, R. F. and Coakley, J. A. (1981).** Energy balance climate models. *Reviews of Geophysics*
  19(1), 91-121. DOI 10.1029/RG019i001p00091.
  The seasonal energy balance model and its solve as an annual mean plus harmonics, the linear outgoing longwave
  radiation `A + B T` (Eq. 7, `--greenhouse-a`), the land heat capacity, and the phase of the seasonal insolation.
  `SeasonalEbm.cpp`, `Insolation.cpp`, `ClimateTypes.hpp`, `ClimateOceanEbm.slang`.
- **Rose, B. E. J., Cronin, T. W. and Bitz, C. M. (2017).** Ice caps and ice belts: the effects of obliquity on
  ice-albedo feedback. *The Astrophysical Journal* 846, 28. DOI 10.3847/1538-4357/aa8306.
  The semiannual harmonic (k = 2) at high obliquity, the freezing rules for ice albedo, and the warm or cold start
  (`--ice-cold`) for worlds with more than one stable state. `SeasonalEbm.cpp`.
- **Ramirez (2023).** A new 2D energy balance model for simulating the climates of rapidly- and
  slowly-rotating terrestrial planets. *The Planetary Science Journal* (arXiv:2310.15992).
  The exact daily-mean insolation (Eq. 5) that replaces the truncated series, and the tidally locked insolation
  (Eq. 6). `Insolation.cpp`.
- **Vladilo, G., Silva, L., Murante, G., Filippi, L. and Provenzale, A. (2015).** Modeling the surface temperature of
  Earth-like planets. *The Astrophysical Journal* 804, 50.
  The scaling of the heat diffusivity with pressure, spin and radius (Eq. 23). `SeasonalEbm.cpp`.

## Winds

- **Held, I. M. and Hou, A. Y. (1980).** Nonlinear axially symmetric circulations in a nearly inviscid atmosphere.
  *Journal of the Atmospheric Sciences* 37, 515-533.
- **Held, I. M. (2000).** The general circulation of the atmosphere. WHOI Geophysical Fluid Dynamics Program
  lectures.
  The scalings of the Hadley cell width with rotation. Our rule, 30 degrees times `(Omega_E / Omega)^(1/2)`, is
  derived from them. `AtmosphereWinds.cpp` (`ComputeHadleyWidthDeg`), `ClimateWinds.slang`.
- **Lindzen, R. S. and Nigam, S. (1987).** On the role of sea surface temperature gradients in forcing low-level
  winds and convergence in the tropics. *Journal of the Atmospheric Sciences* 44, 2418-2436.
  Low-level winds from temperature-driven pressure gradients with linear friction. Our friction balance and thermal
  lows follow this approach. `AtmosphereWinds.cpp`, `ClimateWinds.slang`.

- **Rhines, P. B. (1975).** Waves and turbulence on a beta-plane. *Journal of Fluid Mechanics* 69, 417-443. †
  The number of zonal wind bands grows with the spin. `AtmosphereWinds.cpp` (`ComputeBandCount`).

## Ocean

- **Stommel, H. (1948).** The westward intensification of wind-driven ocean currents. *Transactions, American
  Geophysical Union* 29(2), 202-206. †
  The barotropic gyre streamfunction with linear friction. `OceanCirculation.cpp`, `ClimateOceanEbm.slang`.
- **Marsh, R., Müller, S. A., Yool, A. and Edwards, N. R. (2011).** Incorporation of the C-GOLDSTEIN efficient
  climate model into the GENIE framework. *Geoscientific Model Development* 4, 957-992. DOI 10.5194/gmd-4-957-2011.
  The barotropic flow around each island, from one constraint per island. `OceanCirculation.cpp`.
- **Ekman, V. W. (1905).** On the influence of the earth's rotation on ocean-currents. *Arkiv för Matematik,
  Astronomi och Fysik* 2(11). †
- **Spall, M. A. and Schneider, N. (2016).** Coupled ocean-atmosphere offshore decay scale of cold SST signals along
  upwelling eastern boundaries. *Journal of Climate* 29, 8317-8331. DOI 10.1175/JCLI-D-16-0109.1.
  The Ekman transport (Eq. 2) and coastal upwelling from its divergence. `OceanCirculation.cpp`,
  `ClimateOceanEbm.slang`.
- **Weaver, A. J. et al. (2001).** The UVic Earth System Climate Model: model description, climatology, and
  applications to past, present and future climates. *Atmosphere-Ocean* 39(4), 361-428.
  DOI 10.1080/07055900.2001.9649686.
  The wind stress (Eq. 20: air density 1.25, drag 1e-3). `OceanCirculation.cpp`, `ClimateOceanEbm.slang`.

## Moisture and rain

- **Hergarten, S. and Robl, J. (2022).** The linear feedback precipitation model (LFPM 1.0): a simple and efficient
  model for orographic precipitation in the context of landform evolution modeling. *Geoscientific Model
  Development* 15, 2063-2084. DOI 10.5194/gmd-15-2063-2022.
  The two-component vapour and cloud water model, put on the sphere, and the inflow in the long-range mode for fine
  tiles (Eq. 31). `MoistureLfpm.cpp`, `TileDownscale.cpp`, `ClimateMoisture.slang`.
- **Brenner, Quiquet, Roche and Paillard (2026).** GeoDS (v.1.0): a simple geographical downscaling model for
  long-term precipitation data over complex terrains. *Geoscientific Model Development* 19, 1075-1101.
  DOI 10.5194/gmd-19-1075-2026.
  The directional terrain exposure of the `GeoDsHighPass` tile mode. `TileDownscale.cpp`.
- **Thornthwaite, C. W. (1948).** An approach toward a rational classification of climate. *Geographical Review*
  38(1), 55-94. †
  The potential evapotranspiration and the aridity index. `MoistureLfpm.cpp`.
- **Walsh, R. P. D. and Lawler, D. M. (1981).** Rainfall seasonality: description, spatial patterns and change
  through time. *Weather* 36(7), 201-208. †
  The seasonality index. `MoistureLfpm.cpp`.

## Solver and grid

- **van der Vorst, H. A. (1992).** Bi-CGSTAB: a fast and smoothly converging variant of Bi-CG for the solution of
  nonsymmetric linear systems. *SIAM Journal on Scientific and Statistical Computing* 13(2), 631-644. †
  `BiCgStab.hpp`, `SphereSolver.cpp`, `ClimateScalarOps.slang`, `ClimateBlock2Ops.slang`.
- **Dekker, T. J. (1971).** A floating-point technique for extending the available precision. *Numerische
  Mathematik* 18, 224-242. †
  The double-float outer refinement on the GPU. `ClimateSphere.slang` (with `PlanetSolver/SolverDoubleFloat.slang`).
- **Górski, K. M. et al. (2005).** HEALPix: a framework for high-resolution discretization and fast analysis of data
  distributed on the sphere. *The Astrophysical Journal* 622, 759-771. †
  The nested HEALPix grid. `SphereMeshFV.cpp`.

The Galerkin multigrid preconditioner shares its sources with the continuum solver (`../continuum/REFERENCES.md`).
