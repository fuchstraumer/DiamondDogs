module SceneTemporal;
import LodestoneAttributes;
import LodestoneShims;

// Scene temporal passes, after every layer has written the HDR scene colour:
// 1. SceneTaaResolveCS: Karis-weighted TAA with YCoCg variance clipping.
// 2. SceneExposureReduceCS and SceneAutoExposureCS: log2 luminance reduction and exponential eye adaptation.

__include SceneTemporalBindings;
__include SceneTaa;
__include SceneAutoExposure;
