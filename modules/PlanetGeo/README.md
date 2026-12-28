# PlanetGeo (`planet_geo`)

Geometry for bodies at planet scale, in double precision, with no GPU. Namespace `geo`. PlanetView uses it.

## HEALPix (`geo/Healpix.hpp`)

HEALPix (Gorski et al. 2005) splits the sphere into 12 base faces of equal area. Each face is split into
Nside x Nside pixels, Nside = 2^order. We use the nested scheme only: a pixel's index shifted right by 2 is its
parent, so the pixels of each face form a quadtree, and a run of 4^k indices is one compact patch.

**Face coordinates.** A point on a face is (face, x, y) with x and y in [0, 1], along the face's HEALPix x and y axes.
Pixel (ix, iy) covers x in [ix / Nside, (ix + 1) / Nside). This is the same convention as the `dx`, `dy` offsets of
astropy-healpix (`healpix_to_lonlat(index, dx=, dy=)`).

**The continuous map** `HealpixFaceToDirection` is the closed form of Calabretta and Roukema (2007), as in the HEALPix
C++ library (`xyf2loc`). `HealpixDirectionToFace` is its inverse. Two changes keep positions accurate near the poles,
where 1 - |z| loses digits:

- Face to direction: in a polar cap, sin(theta) comes from the ring distance from the pole, not from sqrt(1 - z^2).
- Direction to face: the distance from the pole is sqrt(3 sin^2(theta) / (1 + |z|)), not sqrt(3 (1 - |z|)).

`HealpixFaceToDirection` also takes 4 face points at once (`math::Batch<double, 4>`). Both branches run and a select keeps one per lane; sin and cos come from `math::SinCos`. It stays within 4e-15
of the scalar map (worst seen 1.3e-15, under 0.01 mm at Earth radius): `SinCos` is within 2 ulp, and phi reaches 2 pi.

**The map is not smooth everywhere.** Inside the 8 polar faces, along |z| = 2/3, its derivative jumps. Positions are
continuous, so a surface made from it has no cracks, but the density of points changes there. Compute normals from
displaced positions, not from the map's derivatives.

**Neighbours** `HealpixNeighbors8` returns W, NW, N, NE, E, SE, S, SW (W = -x, N = +y), the same order as
astropy-healpix. At the 8 face corners where only 3 faces meet, one diagonal is missing (`k_HealpixNoNeighbor`).

For a pixel inside its base face, it adds and subtracts 1 on the interleaved bits of the index. Only a pixel on the
edge of a face uses the face coordinates and the seam tables.

**Whole grids.** `HealpixPixelCenters` writes all pixel centres of one order. `HealpixFaceCorners` writes the
(Nside + 1)^2 pixel corners of one base face, row by row. Both give the same bits as the calls for one point. In the
equatorial belt they read z and sin(theta) from a table of the rings, and cos and sin from a table of the longitudes.
The polar caps call `HealpixFaceToDirection`. For the centres, each south cap pixel is its north twin with -z.

**Checks** (`planet_geo_tests`): against `tests/unit_tests/planet_geo/healpix_reference.txt`, which
`make_healpix_reference.py` writes from astropy-healpix (an independent implementation), orders 0 to 10. Directions
agree to 1e-13; the inverse gives the same face and coordinates to 1e-12 and the same nested index; neighbours agree
exactly, with every pixel checked at orders 0 to 2. A round trip near the north pole stays under 0.1 mm at Earth
radius.

## Surface shapes (`geo/SurfaceShape.hpp`, `geo/SphereShape.hpp`)

A body's surface without its terrain:

- **Root quads**, each with (U, V) in [0, 1] and a quadtree of patches (`PatchAddress`: root, level, x, y).
- **A map** from (root, U, V) to a base position in the body frame, in metres.
- **An up field**, defined at every point, on or off the surface. Heights displace along it.
- **Locate** (a position to the surface point below it) and **Altitude**.

LOD, tiles, the camera's local vertical and collision use only this interface, so a body need not be a sphere.
`SphereShape` is the only shape today: root = HEALPix face, (U, V) = face (x, y), up = radial out. A patch at level L
is the nested pixel at order L (`ToHealpix`, `FromHealpix`), so sphere tiles and simulation cells share one address.

Shapes we keep possible but have not built: spun cylinders (O'Neill habitats) and ringworlds. For these, U wraps
around, and up points toward the spin axis, because centrifugal gravity points away from it. Bodies that are not
round need an arbitrary base mesh (Benyoub and Dupuy 2024, concurrent binary trees on any base mesh) and do not fit
this interface yet.

## GPU (`assets/shaders/common/Geo/ddHealpix.slang`)

The same face map in float, for shaders. A cook that imports `ddHealpix` adds `PLANET_GEO_SHADER_DIR` to its
`INCLUDE_DIRS`.

- `HealpixFaceToDirection(face, xy)`: the absolute unit direction. Use it for directions (up, normals, tile lookups).
  Do not use it for positions: one float step at Earth radius is about 0.5 m.
- `HealpixFaceOffset(face, ref, delta)`: P(ref + delta) - P(ref) on the unit sphere. Every term is written as a
  difference that is small by itself, so the float error scales with the patch, not with the planet. A step across
  |z| = 2/3 is split at the zone boundary. Small half angles use a series sine, because GPU `sin` has only an absolute
  error bound.

**How a vertex is placed.** The CPU calls `SphereShape::PatchReference(patch)`: the patch centre rounded to float
face coordinates (`RefXY`), the remainder to the true centre (`CenterFromRef`), and the exact double position of the
rounded point. The CPU sends `Position - camera` as float. The shader computes
`delta = CenterFromRef + ((du, dv) - 0.5) / 2^level` and places the vertex at
`(Position - camera) + radius * HealpixFaceOffset(Face, RefXY, delta)`, then displaces it along
`HealpixFaceToDirection`.

**Why not interpolate control points.** A 4 x 4 bicubic grid per patch (the usual answer) was measured first. It fails
near the poles and across the kink: 266 m of error in a 39 km patch, and kilometres in coarse patches. The difference
form is exact at every level, so there is one path for all levels.

**Checks** (`PlanetGeoGpuTest`): 1024 vertices per level, levels 0 to 22, every third patch at a pole, against the
double map. The offset error is 5e-7 to 8e-7 of the patch width at every level (0.9 mm in a 1.6 km patch at Earth
radius; 3.6 m for a whole face). Absolute directions are within 1e-6.

## Drainage (`geo/Drainage.hpp`)

`ClassifyDrainage(healpix_order, elevation_m, planet_radius_m)` finds where water goes on the whole planet, on the nested
HEALPix cells of one height field (metres above sea level). It changes no height. CPU, about 30 ms at order 7.
PlanetView draws it; PlanetContinuumSphere can call it at its capture cadence. Tests: `planet_geo_tests`, suite
`Drainage`. Ocean cells are the cells below sea level (an enclosed basin below sea level counts as ocean).

- **Priority-flood** (Barnes, Lehman and Mulla 2014) from the coastal land cells: each land cell gets a filled level,
  the lowest height that water must rise to on a path to the ocean. Equal levels pop first in, first out, so flow
  crosses a flat toward its outlet. The pop order is a topological order: a cell's receiver always pops before it.
- **Receiver:** steepest descent on the filled surface (diagonal neighbours count sqrt(2) further); on a flat,
  a filled depression included, the flood parent. Both go to a cell that popped earlier, so no path has a cycle.
- **Drainage area:** each cell gives its total to its receiver, in reverse pop order. The HEALPix cells have equal
  area. **Outlet:** the last land cell on the path, which labels the basin.
- **Closed depressions:** the cells with a filled level above their elevation, joined by neighbours at the same
  level. Each records its spill level, spill cell (the first cell on the path out), cell count and depth. They are
  recorded, not filled: precipitation later decides which become lakes, terminal basins or breached channels.
- **No ocean:** the planet drains to its lowest cell.
- **Distances** (great circles between cell centres, in km):
  - `DistanceToOutlet_km`: the flow-path length to the outlet, in pop order (a cell adds its step to its receiver's).
  - `MeanTransport_km`: the mean flow-path length from every cell upstream to this one, each upstream cell with the
    same weight. In reverse pop order, each cell gives its receiver its upstream cell count `n` and its path sum
    `s`, and the receiver adds `s + n * step`. It stands in for the material contract's `transport_distance_km`
    (rounding and grain size of sediment) until erosion weights each source by how much it erodes. At order 7 a
    step is about 50 km, so it is a regional value.

## Stratigraphy (`geo/Strata.hpp`, `assets/shaders/common/Geo/ddStrata.slang`)

The stratigraphy function s(p): which rock layer is at a 3D point. Erosion (K from the layer), the terrain shader
(the material) and the Megascans selector all call it, so they agree on the rock. It has no state and reads no
grid: the same inputs give the same answer anywhere. Three copies, which must stay equal:

- `geo::EvaluateStrata` (double): the reference.
- `ddStrata.slang` (`EvaluateStrata`, `StrataDatum`): the GPU copy. A cook that imports it adds
  `PLANET_GEO_SHADER_DIR` to `INCLUDE_DIRS`, as for ddHealpix.
- `applications/PlanetGen/scripts/erosion/strata.py`: the numpy copy for the E0 harness.

**Inputs.** `u`: the horizontal position in a local frame that the caller chooses (m). `z`: the elevation (m). In
float, keep `|u|` under about 1000 km (0.1 m steps). For erosion, `z` is the elevation in the rock frame (the height
minus the uplift so far), so the layers move with the rock.

**The datum** is a surface that every layer is parallel to:

    datum(u) = Datum + Dip . u + fold(w) + throw(w),   w = u + WarpAmplitude * (N(u / L_w), N'(u / L_w))

- `fold`: a wave across `FoldAxis` with wavelength L, a blend of sine and chevron (`Sharpness`). The amplitude
  makes the steepest limb dip at `acos(Shortening)` (buckle folds; material contract, `fold_shortening`):
  `A = tan(acos(lambda)) / (k ((1 - s) + s 2/pi))`, k = 2 pi / L. `PlungeVariation` scales it down by up to that
  fraction along the axis with a second noise, so folds plunge and close.
- `throw`: vertical faults, parallel planes `FaultSpacing_m` apart across `FaultNormal`; each block moves by its own
  hashed throw in `[-FaultThrow_m, FaultThrow_m]`.
- `N`: 2D gradient noise in [-1, 1] (8 gradient directions, quintic fade), hashed with lowbias32 (Chris Wellons).
  It is integer and table based, so the three copies give the same values.

**The layer.** `Depth = datum - z`. Layers `0 .. LayerCount - 1` repeat with depth (their thicknesses sum to the
period), above the datum too; below `BasementDepth_m`, with `HasBasement`, the point is the basement (index
`LayerCount`). Each layer has a thickness, an erodibility (the stream-power K multiplier), a talus angle, a rock
family and a colour. Thin beds inside a layer (`BedThickness_m`, `BedContrast`) are data for the caller. `ContactDistance_m` is the depth distance to the nearest contact, for blends.

**Bands of the basement** (`StrataBands`): a second rock where a noise of the caller is under a threshold. `EvaluateStrata` does not know the bands.

**Bent edges.** `BendStrataEdge` moves a point by noise from 60 km down, in octaves. Use it to read a map with coarse cells, so that its straight edges become natural lines.
`StrataBend` in ddStrata returns the same shift (not the moved point) on the GPU.

**Four points at once.** `StrataHash`, `StrataNoise` and `BendStrataEdge` also take a `math::Batch` of four, with the same bits
as for one point. The functions with a 4 in the name are the older `DoubleVector` forms of the same code.
The coordinates of the noise must be in [-2^31, 2^31). For `BendStrataEdge`, this applies to each coordinate divided by the finest wavelength. cl does not fuse `a * b + c` and clang-cl does, so the lane code uses
a fused multiply-add only with clang.

**The bedding normal** (the Megascans selector's request, 2026-12-14): the unit normal of the layer plane, up,
`normalize(-d datum / du, 1)`. It is exact: the derivatives of the noise, the warp (its Jacobian), the folds, the
plunge and the dip. Faults move blocks and do not tilt them. At a chevron hinge the slope jumps; the hinge takes 0.
Banded textures align to this normal, so bands follow the folds and do not cut flat across them.

**GPU layout.** `geo::PackStrataGpu` writes `geo::StrataGpuModel`, the `StrataModel` struct of ddStrata: six
float4, one uint4, then nine layer records (the layers, the basement, the rock of its bands). Only float4 and uint4 members, so the
std430 layout is the C++ layout (a `static_assert` checks the size).

**Checks.**
- `planet_geo_tests` (suite `Strata`): limb dips (sine and chevron) against `acos(Shortening)`, layers and
  basement, faults, the noise and the bedding normal against central differences (1e-6).
- `StrataGpuTest`: four models x 8192 points at up to 100 km, GPU against double. Datum within 4.4 cm, noise within
  8e-7, normal within 4.5e-5, no layer mismatch (points within 0.15 m of a contact or fault plane are skipped,
  about 1.2%; chevron hinges 0.2%).
- `strata_check.py --dump <folder>` on the samples that `StrataGpuTest --dump=<folder>` writes: the numpy copy
  equals the C++ copy (0 difference on all 32768 samples, 2026-12-14).

## Precision

Positions are `math::Double3` (`math/MathDouble.hpp`). Leave double early: subtract two positions (a point minus the
camera, a vertex minus its patch origin), then convert the small result to float.
