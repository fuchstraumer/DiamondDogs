# NoiseGraph

The noise field library's cook, and its nodes as kinds of the content compiler (`noise_kinds`, namespace `noise`). The Slang is in `assets/shaders/compute/Noise`, and its README explains the math and credits the sources.

## Targets

| Target | What |
|---|---|
| `noise_kinds` | `include/NoiseKinds.hpp`: the parameters of each node, and `RegisterNoiseKinds`. |
| `noise_shaders` | Cooks the study kernels (value and gradient into a buffer). |
| `NoiseHeightmaps` | Headless study app: heightmaps, and the check of the autodiff gradient. |

An app that uses `noise_kinds` cooks `NOISE_NODE_SHADER_MODULES` into its own bundle, and calls `RegisterNoiseKinds(batch, registry)` before `Freeze()`.

## The Nodes

Each result is one `R32Float` image with the payload tag `Field2D`, so every output fits every slot.

| Kind | Slots | Notes |
|---|---|---|
| `noise.Fbm`, `noise.Billow`, `noise.RidgedMulti`, `noise.Swiss`, `noise.Jordan` | none | One kind for each octave rule, because each rule has other parameters. The basis is a parameter. |
| `noise.Cellular` | none | Distances in cells, not in [-1, 1]. |
| `noise.Constant` | none | |
| `noise.ScaleBias`, `noise.Abs`, `noise.Invert`, `noise.Clamp`, `noise.Exponent`, `noise.Curve`, `noise.Terrace` | `Source` | A curve has 4 to 12 points, and a terrace 2 to 12 levels. |
| `noise.Add`, `noise.Multiply`, `noise.Min`, `noise.Max` | `Left`, `Right` | |
| `noise.Power` | `Base`, `Exponent` | |
| `noise.Blend` | `Left`, `Right`, `Control` | |
| `noise.Select` | `Inside`, `Outside`, `Control` | |

## Design

- **All parameters are push constants.** No kernel has a variant axis, so an edit of any parameter, the basis included, needs no other shader. The limit of 128 bytes is why a curve has 12 points and not the 16 of the fused graphs.
- **The value nodes use the math of the fused graphs** (`NodesValue.slang`), with a `Const` for each input. So there is one definition of each node.
- **Ranges of single fields are in `Describe`**, for a parameter panel. A rule that compares fields (points in order, `Lower` below `Upper`, equal sizes) fails the run with a text for the author.
- **Each source node has its own `GridArea`** (size, origin, extent). Two inputs of one node must have the same size. The kinds are in one list (`NoiseKindList`), and every one whose parameters have a `Grid` gets the area. An editor gives all sources one area with `WithGridArea()`, as `graphdoc::GraphSettings`.

## Not Yet

- `Warp`, `Affine` and turbulence: they read their input at other positions, and need sampled images with a border.
- A fused graph (mode B) as a kind.

## Tests

`NoiseKindsTest` runs one graph with every kind on the GPU. It compares every texel of 49 nodes with a reference in double. The reference has no code of the shaders: it finds gradients as differences of values, and simplex noise as a sum over all lattice points around. The largest error is 7e-5 (Jordan on simplex), and most are below 1e-6. `--gallery=<folder>` writes 512 x 512 images of the source nodes and a small terrain.
