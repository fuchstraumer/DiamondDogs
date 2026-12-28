# Tile viewer

A small globe in the browser that zooms from the whole planet down to the finest erosion tiles. It is a test tool for the tile tree (erosion README, "Cascade Levels, Borders, Anchoring, and Tile Trees"), not the engine's viewer.

```powershell
py -3.13 applications/PlanetGen/scripts/tile_viewer/server.py build/planetgen_captures/runs/tiles
```

Then open `http://127.0.0.1:8765`. The server listens on this computer only.

| File | Does |
|---|---|
| `tile_grid.py` | Where tiles lie, and how they join: the core of 384 cells counts, with a fade of 24 cells to each side |
| `seams.py <run>` | How well neighbours agree: height, relief and rivers in the strip that both hold |
| `export_place.py <run> <cut> <planet run> <frame>` | Makes `<run>/web`: one square of heights and layers per level. The outer edge of a level fades into the level around it |
| `server.py <folder of runs>` | Serves each run with a `web` folder. `/probe` reads single cells from the `.npy` files of the tiles |
| `index.html`, `viewer.css`, `viewer.js` | The viewer: WebGL 2, no libraries |

- **Controls:** drag to move, wheel to zoom to the pointer, right-drag to tilt and turn, double-click to fly there. Keys: arrows, `+`, `-`, `q`, `e`, `r`, `f`.
- **To judge the tiles:** "Fade the seams" off shows each tile as it is, "Show tile borders" draws the cores, "Tint each level" shows which level you look at.
- **The numbers under the pointer are the tile's own**, not the joined picture.
- Each level is one height field with a hole for each finer one: a piece can reach over the edge of the level above it. Points are computed relative to the centre of their chunk and to the eye, so cells of 20 m stay steady on a sphere of 6371 km.
- Needs numpy, scipy, Pillow and astropy-healpix, and `tools/pcon.py` beside the captures.
