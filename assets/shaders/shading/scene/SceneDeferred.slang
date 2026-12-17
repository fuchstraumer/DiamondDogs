module SceneDeferred;
import LodestoneAttributes;
import LodestoneShims;

// The shared opaque deferred scene (modules/SceneDeferred/README.md):
// 1. SceneGBufferClearVS / FS: clears the GBuffer, SceneEmissive and the depth (a draw of zero vertices).
// 2. SceneTileResetCS, SceneTileClassifyCS, SceneTileArgsCS: 8x8 tile lists, one per shading class.
// 3. SceneSkyCS: class 0 (sky) tiles.
// 4. SceneStandardLightingCS: class 1 (standard PBR) tiles.
// 5. SceneOpaqueDepthCopyCS: the opaque depth, before a water layer writes the scene depth.

__include SceneDeferredBindings;
__include SceneTiles;
__include SceneLighting;
