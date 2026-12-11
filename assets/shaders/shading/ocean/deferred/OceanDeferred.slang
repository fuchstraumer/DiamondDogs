module OceanDeferred;
import LodestoneAttributes;
import LodestoneShims;

// OceanDeferred.slang
// The ocean water layer, after the opaque scene is lit (modules/Ocean/README.md):
// 1. OceanSpecularAaCS: Toksvig / Kaplanyan (2016) Screen-Space Specular Normal Variance AA.
// 2. OceanDeferredLightingCS: water shading over the lit opaque scene: refraction of the opaque colour, SSR, and
//    aerial perspective. Pixels with no water pass the opaque colour through.

__include OceanDeferredBindings;
__include OceanDeferredCommon;
__include OceanLighting;
__include SpecularAA;

