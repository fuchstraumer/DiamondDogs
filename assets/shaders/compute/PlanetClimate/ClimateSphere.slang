module ClimateSphere;
import LodestoneAttributes;
import SolverDoubleFloat;
import SolverReductions;
import SolverBicgScalars;
import SolverDirectInvert;

// Credits: North, Cahalan and Coakley (1981); Hergarten and Robl (2022); Stommel (1948); van der Vorst
//   (1992); Dekker (1971).
// References: applications/PlanetGen/climate/REFERENCES.md

// GPU linear solver operators for PlanetGen Climate (Stommel, EBM T0/T1/T2, LFPM).
// Option A precision: fp32 inner BiCGStab + row-scaled fp16 MG preconditioner + Dekker double-float
// outer iterative refinement and compensated dot products (zero shaderFloat64, WebGPU-safe).

__include "ClimateBindings";
__include "ClimateScalarOps";
__include "ClimateBlock2Ops";
__include "ClimateOceanEbm";
__include "ClimateWinds";
__include "ClimateMoisture";
