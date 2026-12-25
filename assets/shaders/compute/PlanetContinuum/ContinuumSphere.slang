module ContinuumSphere;
import LodestoneAttributes;
import SolverBicgScalars;
import SolverDirectInvert;
import SolverReductions;

// Credits: England and McKenzie (1982); Clark and Royden (2000); Gorski et al. (2005); van der Vorst (1992);
//   Sandip, Raess and Morlighem (2024).
// References: applications/PlanetGen/continuum/REFERENCES.md

// Spherical nested-HEALPix thin-viscous-sheet continuum L0.
// Velocity solve: England and McKenzie (1982) thin-viscous-sheet operator in cell-centered 3D tangent
// velocity (v . r = 0) with compact-normal Finite-Volume edge tractions, solved via Galerkin multigrid
// BiCGStab (or accelerated pseudo-transient, FastIceFlo; Sandip, Raess, and Morlighem, GMD 17, 899, 2024).
// Advection: unsplit 2D Finite-Volume SSP-RK2 (Heun) with per-edge MC MUSCL and
// cell-normal multi-dimensional THINC/QQ (Xie and Xiao, JCP 349, 2017).
// Lower-crustal channel flow: Clark and Royden (2000) explicit conservative diffusion.
// HEALPix VecToPix for GPU map rendering follows Gorski et al. (2005, ApJ 622:759).

__include Sphere.Bindings;
__include Sphere.Common;
__include Sphere.Prep;
__include Sphere.Operator;
__include Sphere.Strain;
__include Sphere.Advect;
__include Sphere.Surface;
__include Sphere.Visual;
__include Sphere.Multigrid;
__include Sphere.Galerkin;
__include Sphere.Mantle;
__include Sphere.Ocean;
__include Sphere.Flexure;
__include Sphere.Markers.Common;
__include Sphere.Markers.Allocator;
__include Sphere.Markers.Advect;
__include Sphere.Markers.TileSortP2G;
