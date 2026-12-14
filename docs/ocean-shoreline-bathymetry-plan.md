# Ocean: shorelines and bathymetry from PlanetGen (future plan)

Logged 2026-12-14 by the ocean agent from Duet's research notes. The full notes are the artifact
"Driving OceanFft from PlanetGen shores and bathymetry":
https://claude.ai/artifact/4VQ6zvuJebFsNTCqguZcAw

**Status: research only. This plan is not ready to implement. Do not change code for it.**

## Principles

- The FFT spectrum stays deep-water and spatially homogeneous. `SeaState::Depth` stays a global scalar for now.
- Coasts come in from outside the FFT. They do not change the spectrum.
- Keep wakes possible:
  - All displacement layers sum in one place, before the Jacobian foam.
  - No coast gets its own baked mesh.

## Coastal clipmap

- The clipmap is centred on the camera, in the ocean's tangent frame. Its size is about 8 levels of 512^2 RGBA16F.
- Each texel holds:
  - water depth
  - water surface height
  - signed distance to the shore
  - the shore normal
- The ocean samples the clipmap the same way it samples the sea-state mask today.

## Data gap

- PlanetGen cells are 25 to 50 km wide and have no shelf or slope.
- Until PlanetGen has erosion tiles and a shelf pass, the nearshore profile comes from the distance to the coast,
  through a Dean-type profile.

## Phases

0. Put the ocean on the planet. `PlanetRadius` comes from the body, not from 6371 km.
1. The first coastal features:
   - The L0 coast distance and the clipmap.
   - A per-cascade depth factor: TMA/Kitaigorodskii plus Green's law shoaling. This uses the same mechanism as
     `CascadeSeaStateEnergy`.
   - Waterline foam, fed into the foam stepper.
2. Shoaling and shelter:
   - A swell phase warp for wave shortening and refraction.
   - Optional: a ray-traced refraction field.
   - Sheltering fed into the sea-state mask.
3. A surf layer driven by shore distance, and wave cages.
4. A real seabed from erosion.

## Open questions

- Which module owns the clipmap: Ocean or PlanetView?
- Phase warp or depth-classed spectra? A prototype must decide.
- Is a water-surface-wavelets spike worth the work?
