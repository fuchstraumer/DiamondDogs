# Continuum references

This file credits the published work that the continuum (the L0 plate and crust model) is built on. It is a list of
credit, not documentation: `README.md` explains the model. The shaders are in
`assets/shaders/compute/PlanetContinuum` and `assets/shaders/compute/PlanetSolver`.

The equations and methods below are the work of these authors. The adaptation to a nested HEALPix sphere on the GPU,
and the errors in it, are ours.

Marks:

- A DOI comes from the paper library index. It is checked against the paper.
- † marks an entry that is not in the paper library. Its details come from memory and are not checked.

## Crust and lithosphere

- **England, P. and McKenzie, D. (1982).** A thin viscous sheet model for continental deformation. *Geophysical
  Journal of the Royal Astronomical Society* 70, 295-321. †
  The thin viscous sheet: the velocity solve, the power-law stress from the strain rate, and the depth-integrated
  stiffness. `ContinuumSphere.slang`, `Sphere/Operator.slang`, `Sphere/Prep.slang`, `Sphere/Strain.slang`.
- **McKenzie, D. (1978).** Some remarks on the development of sedimentary basins. *Earth and Planetary Science
  Letters* 40, 25-32. †
  Uniform stretching, and the lithosphere cooling time `tau_heal` = 62.8 My. `sphere/SphereConstants.hpp`.
- **Huismans, R. S. and Beaumont, C. (2003).** Symmetric and asymmetric lithospheric extension: relative effects of
  frictional-plastic and viscous strain softening. *Journal of Geophysical Research* 108(B10). †
- **Huismans, R. and Beaumont, C. (2011).** Depth-dependent extension, two-stage breakup and cratonic underplating at
  rifted margins. *Nature* 473, 74-78. †
- **Brune, S., Heine, C., Pérez-Gussinyé, M. and Sobolev, S. V. (2014).** Rift migration explains continental margin
  asymmetry and crustal hyper-extension. *Nature Communications* 5, 4014. †
  These three give the strain weakening (30 times over a strain of 0.5 to 1.5). `sphere/SphereConstants.hpp`.
- **Pérez-Gussinyé, M. and Reston, T. J. (2001).** Rheological evolution during extension at nonvolcanic rifted
  margins: onset of serpentinization and development of detachments leading to continental breakup. *Journal of
  Geophysical Research* 106(B3), 3961-3975. †
  The stretching factor at which the whole crust is brittle. `sphere/SphereConstants.hpp`.
- **Clark, M. K. and Royden, L. H. (2000).** Topographic ooze: building the eastern margin of Tibet by lower crustal
  flow. *Geology* 28(8), 703-706. †
  Lower-crustal channel flow. `Sphere/Surface.slang`, `sphere/SphereTransportPasses.cpp`.
- **Culling, W. E. H. (1960).** Analytical theory of erosion. *Journal of Geology* 68(3), 336-344. †
  Hillslope transport as diffusion, for subaerial denudation. `Sphere/Surface.slang`.
- **Turcotte, D. L. and Schubert, G.** *Geodynamics*, chapter 3 (book). †
- **Watts, A. B.** *Isostasy and Flexure of the Lithosphere* (book). †
  Elastic flexural isostasy. `Sphere/Flexure.slang`.

## Ocean floor, hotspots and mantle

- **Parsons, B. and Sclater, J. G. (1977).** An analysis of the variation of ocean floor bathymetry and heat flow with
  age. *Journal of Geophysical Research* 82(5), 803-827. †
  Thermal subsidence of the ocean floor with age. `Sphere/Ocean.slang`, the elevation law in
  `sphere/SphereRunner.cpp`.
- **Jarrard, R. D. (1986).** Relations among subduction parameters. *Reviews of Geophysics* 24(2), 217-284. †
  Context for the arc distances in `Sphere/Ocean.slang`. The rule there is our design choice, not a law from the
  paper.
- **Clift, P. D., Vannucchi, P. and Morgan, J. P. (2009).** Crustal redistribution, crust-mantle recycling and
  Phanerozoic evolution of the continental crust. *Earth-Science Reviews* 97, 80-104.
  DOI 10.1016/j.earscirev.2009.10.003.
  The global intraplate volcanic flux and the crust balance at trenches. `sphere/SphereConstants.hpp`,
  `Sphere/Ocean.slang`.
- **Robinson, J. E. and Eakins, B. W. (2006).** Calculated volumes of individual shield volcanoes at the young end of
  the Hawaiian Ridge. *Journal of Volcanology and Geothermal Research* 151, 309-317. †
  The Hawaii supply rate for hotspots. `sphere/SphereConstants.hpp`.
- **Arnould, M., Coltice, N., Flament, N. and Mallard, C. (2020).** Plate tectonics and mantle controls on plume
  dynamics. *Earth and Planetary Science Letters* 547, 116439. DOI 10.1016/j.epsl.2020.116439.
  The minimum radii of dynamic topography. `Sphere/Mantle.slang`.

## Solver and numerics

- **van der Vorst, H. A. (1992).** Bi-CGSTAB: a fast and smoothly converging variant of Bi-CG for the solution of
  nonsymmetric linear systems. *SIAM Journal on Scientific and Statistical Computing* 13(2), 631-644. †
  The BiCGStab iteration. `PlanetSolver/SolverBicgScalars.slang`, `../solver/GpuBicgStab*`.
- **Baker, A. H., Falgout, R. D., Kolev, T. V. and Yang, U. M. (2011).** Multigrid smoothers for ultraparallel
  computing. *SIAM Journal on Scientific Computing* 33.
  The l1 Jacobi smoother on the Galerkin levels. `Sphere/Galerkin.slang`.
- **Lu, Yuan, Mo and Hu (2025).** Fast Galerkin Multigrid Method for Unstructured Meshes. *ACM Transactions on
  Graphics* 44(6), Article 179. DOI 10.1145/3763327.
  The case for Galerkin coarse operators, and a comparison for our V-cycle (`README.md`, "Why Galerkin").
- **Sandip, A., Räss, L. and Morlighem, M. (2024).** FastIceFlo. *Geoscientific Model Development* 17, 899.
  † (the title is not checked)
  The accelerated pseudo-transient solve (`--solver=pt`). `ContinuumSphere.slang`.
- **Jasak, H. (1996).** Error analysis and estimation for the finite volume method with applications to fluid flows.
  PhD thesis, Imperial College London. †
  The non-orthogonal correction of the edge derivative. `Sphere/Operator.slang`.
- **Kahan, W. (1965).** Further remarks on reducing truncation errors. *Communications of the ACM* 8(1), 40. †
  Compensated sums. `Sphere/Ocean.slang`.
- **Dekker, T. J. (1971).** A floating-point technique for extending the available precision. *Numerische
  Mathematik* 18, 224-242. †
- **Knuth, D. E. (1969).** *The Art of Computer Programming*, volume 2: Seminumerical Algorithms (book). †
  Double-float arithmetic (the exact sum and product). `PlanetSolver/SolverDoubleFloat.slang`,
  `../solver/GpuSolverTypes.hpp`.

## Sphere, hashing and geometry

- **Górski, K. M., Hivon, E., Banday, A. J., Wandelt, B. D., Hansen, F. K., Reinecke, M. and Bartelmann, M. (2005).**
  HEALPix: a framework for high-resolution discretization and fast analysis of data distributed on the sphere. *The
  Astrophysical Journal* 622, 759-771. †
  The nested HEALPix grid and its pixel lookup. `ContinuumSphere.slang`, `Sphere/Visual.slang`.
- **Duff, T., Burgess, J., Christensen, P., Hery, C., Kensler, A., Liani, M. and Villemin, R. (2017).** Building an
  orthonormal basis, revisited. *Journal of Computer Graphics Techniques* 6(1). †
  The branchless tangent basis. `Sphere/Common.slang`.
- **Jarzynski, M. and Olano, M. (2020).** Hash functions for GPU rendering. *Journal of Computer Graphics Techniques*
  9(3). †
  The PCG hash. `Sphere/Mantle.slang`.

## Basins at capture time

- **Barnes, R., Lehman, C. and Mulla, D. (2014).** Priority-flood: an optimal depression-filling and
  watershed-labeling algorithm for digital elevation models. *Computers & Geosciences* 62, 117-127. †
  The priority flood on the capture surface (`README.md`, "Partial basin infill").
- **Lindsay, J. B. (2016).** Efficient hybrid breaching-filling sink removal methods for flow path enforcement in
  digital elevation models. *Hydrological Processes* 30(6), 846-857. †
  The breach depth for river cuts that L0 cannot resolve.
