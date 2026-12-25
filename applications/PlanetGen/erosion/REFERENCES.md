# Erosion references

This file credits the published work that the erosion levels are built on. It is a list of credit, not
documentation: `README.md` explains the model. It covers `erosion/`, `patch/` and the shaders in
`assets/shaders/compute/PlanetErosion`.

The equations and algorithms below are the work of these authors. The adaptation to cascaded GPU levels, and the
errors in it, are ours.

Marks:

- A DOI comes from the paper library index. It is checked against the paper.
- † marks an entry that is not in the paper library. Its details come from memory and are not checked.
- An equation number comes from the paper library brief.

## Rivers and sediment

- **Braun, J. and Willett, S. D. (2013).** A very efficient O(n), implicit and parallel method to solve the stream
  power equation governing fluvial incision and landscape evolution. *Geomorphology* 180-181, 170-179. †
  The implicit stream power cut. `Erosion/Erode.slang`, `ErosionGraph.cpp`.
- **Yuan, X., Braun, J., Guerit, L., Rouby, D. and Cordonnier, G. (2019).** A new efficient method to solve the
  stream power law model taking into account sediment deposition. *Journal of Geophysical Research: Earth Surface*
  124(6), 1346-1365. DOI 10.1029/2018JF004867.
  Sediment transport and deposition S1 (the `G` term). `Erosion/Drainage.slang`, `Erosion/Erode.slang`,
  `Erosion/Bindings.slang`, `ErosionGraph.cpp`.
- **Roering, J. J., Kirchner, J. W. and Dietrich, W. E. (1999).** Evidence for nonlinear, diffusive sediment
  transport on hillslopes and implications for landscape morphology. *Water Resources Research* 35(3), 853-870. †
  Nonlinear hillslope creep, `q = D S / (1 - (S / S_c)^2)`. `Erosion/Erode.slang`, `ErosionLevel.cpp`.
- **Smith, R. B. and Barstad, I. (2004).** A linear theory of orographic precipitation. *Journal of the Atmospheric
  Sciences* 61, 1377-1391. †
  Orographic rain on each level. `Erosion/Orographic.slang`, `ErosionGraph.cpp`, `ErosionOptions.cpp`.

## Depressions, lakes and routing

- **Barnes, R., Lehman, C. and Mulla, D. (2014).** Priority-flood: an optimal depression-filling and
  watershed-labeling algorithm for digital elevation models. *Computers & Geosciences* 62, 117-127. †
  Depression fill and an acyclic D8 tree. `ErosionFlood.hpp`, `ErosionLevel.cpp`, `../patch/PatchTransforms.cpp`.
- **Planchon, O. and Darboux, F. (2001).** A fast, simple and versatile algorithm to fill the depressions of digital
  elevation models. *Catena* 46, 159-176. †
  The depression fill on the GPU. `Erosion/Drainage.slang`, `ErosionGraph.cpp`, `ErosionLevel.cpp`.
- **Barnes, R., Callaghan, K. L. and Wickert, A. D. (2020).** Computing water flow through complex landscapes, part
  2: finding hierarchies in depressions and morphological segmentations. *Earth Surface Dynamics* 8. †
- **Barnes, R., Callaghan, K. L. and Wickert, A. D. (2021).** Computing water flow through complex landscapes, part
  3: Fill-Spill-Merge: flow routing in depression hierarchies. *Earth Surface Dynamics* 9, 105-121.
  DOI 10.5194/esurf-9-105-2021.
  The depression hierarchy and fill-spill-merge for lakes. `ErosionLakes.cpp`.
- **Kahn, A. B. (1962).** Topological sorting of large networks. *Communications of the ACM* 5(11), 558-562. †
  The topological order for drainage area. `../patch/PatchTransforms.cpp`.

## Glaciers

- **Cordonnier, G., Jouvet, G., Peytavie, A., Braun, J., Cani, M.-P., Benes, B., Galin, E., Guérin, E. and Gain, J.
  (2023).** Forming terrains by glacial erosion. *ACM Transactions on Graphics* 42(4) (SIGGRAPH 2023).
  DOI 10.1145/3592424.
  The ice mass balance (Eq. 2) and the glacier model. `Erosion/Glacial.slang`.
- **Hergarten, S. (2021).** Modeling glacial and fluvial landform evolution at large scales using a stream-power
  approach. *Earth Surface Dynamics* 9, 937. †
- **Liebl, M., Robl, J., Hergarten, S. and Egholm, D. L. (2023).** Modeling large-scale landform evolution with a
  stream power law for glacial erosion (OpenLEM v37). *Geoscientific Model Development* 16, 1315-1333.
  DOI 10.5194/gmd-16-1315-2023.
  These two give the glacial stream power approach (`README.md`, "Rules for the passes").
- **Hallet, B. (1979).** A theoretical model of glacial abrasion. *Journal of Glaciology* 23(89), 39-50. †
  Abrasion proportional to the sliding speed. `Erosion/Glacial.slang`.
- **Alley, R. B., Lawson, D. E., Larson, G. J., Evenson, E. B. and Baker, G. S. (2003).** Stabilizing feedbacks in
  glacier-bed erosion. *Nature* 422, 508-511. †
  A bed that climbs too steeply is not cut. The two slope factors are from our research note and are not checked in
  the paper. `Erosion/Glacial.slang`.

## Cascade levels and patch tools

- **Felzenszwalb, P. F. and Huttenlocher, D. P. (2012).** Distance transforms of sampled functions. *Theory of
  Computing* 8, 415-428. †
  The exact Euclidean distance transform between levels. `Erosion/Cascade.slang`, `ErosionCascade.cpp`.
- **Kahan, W. (1965).** Further remarks on reducing truncation errors. *Communications of the ACM* 8(1), 40. †
  Compensated sums in the audit ledger. `Erosion/Audit.slang`, `Erosion/Bindings.slang`.
- **Cabral, B. and Leedom, L. C. (1993).** Imaging vector fields using line integral convolution. *SIGGRAPH 1993*. †
  Noise that follows the fold direction (`../patch/FoldFields.cpp`; `../patch/README.md`, "Fields along the folds").
