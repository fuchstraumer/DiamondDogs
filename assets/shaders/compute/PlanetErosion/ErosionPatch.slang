module ErosionPatch;

// L1 GPU erosion on a gnomonic patch (LD4 shared 3D stratigraphy, LD5 terrain-state bundle).
// Split by stage under Erosion/ to keep each compute kernel easy to read and audit.
__include "Erosion/Bindings";
__include "Erosion/Common";
__include "Erosion/Core";
__include "Erosion/Drainage";
__include "Erosion/Erode";
__include "Erosion/Talus";
__include "Erosion/Lateral";
__include "Erosion/Coastal";
__include "Erosion/Glacial";
__include "Erosion/Amplify";
__include "Erosion/Perturb";
__include "Erosion/Cascade";
__include "Erosion/Fft";
__include "Erosion/Orographic";
__include "Erosion/Audit";
