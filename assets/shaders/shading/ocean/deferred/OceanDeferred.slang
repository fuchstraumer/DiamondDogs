module OceanDeferred;
import LodestoneAttributes;
import LodestoneShims;

__include OceanDeferredBindings;
__include OceanDeferredCommon;
__include HiZDownsample;
__include OceanAutoExposure;
__include OceanLighting;
__include OceanTaa;
__include SpecularAA;

// OceanDeferred.slang
// Deferred ocean rendering post-passes:
// 1. OceanSpecularAaCS: Toksvig / Kaplanyan (2016) Screen-Space Specular Normal Variance AA.
// 2. OceanHiZDownsampleCS: Reverse-Z hierarchical depth downsampling.
// 3. OceanDeferredLightingCS: Deferred shading, dual-depth refraction, SSR, and aerial perspective.
// 4. OceanTaaResolveCS: Variance-clipped Karis-weighted Temporal Antialiasing.

internal static const float DEFERRED_INV_PI = 0.31830988618379067154f;
