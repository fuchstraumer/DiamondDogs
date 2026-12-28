module ClimateSphere;
import LodestoneAttributes;
import LodestoneBuffers;
import SolverDoubleFloat;
import SolverReductions;
import SolverBicgScalars;
import SolverDirectInvert;

// GPU linear solver operators for PlanetGen Climate (EBM T0/T1/T2, Matsuno-Gill, LFPM).
// Option A precision: fp32 inner BiCGStab + row-scaled fp16 MG preconditioner + Dekker double-float
// outer iterative refinement and compensated dot products (zero shaderFloat64, WebGPU-safe).

__include "ClimateBindings";
__include "ClimateScalarOps";
__include "ClimateBlock2Ops";
__include "ClimateRadiation";
__include "ClimateOceanEbm";
__include "ClimateWinds";
__include "ClimateMoisture";
