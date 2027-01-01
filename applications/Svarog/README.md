# Svarog

Windowed Verity world sandbox. It shows, spawns, picks and moves placeholder primitives (`Box`, `Prism`, `Cylinder`,
`Sphere`) of a `world.Level` over a live `VerityHost`.

## Options

- `--project=<dir>`: opens a Verity project, and seeds a flat-plane level when `<dir>` is empty. Without it, Svarog
  seeds a temporary project with four starter primitives.
- `--tool-port=<port>`: serves `vy::tools::VerityToolSet` on a loopback `agent::ToolServer` (`0` picks a port and
  prints it).
- `--frames=<N>`: exits after `N` frames.
- `--paper-white=<nits>`: sets the display paper white. Use 80 when you capture the window.
- `--theme=<name>`: `gilded-ink` (the default), `deep-space`, `fjord` or `slate`. **Edit > Editor > Color theme**
  changes it while Svarog runs. The choice is not saved.

## Layout

The arrangement follows Unreal Engine 5.

| Place | Holds |
|---|---|
| Top | File (save and load view), Edit (undo, redo, color theme), View (reset layout). |
| Left | **Place**: one tile for each primitive. |
| Center | The 3D view, with its toolbar: select, move, rotate, focus, undo, redo. |
| Right | **Outliner** over **Details**. |
| Bottom | **Content** (asset tiles) and **Output log**, as tabs. |
| Status bar | The item count and the command line. |

Panels use the compact density of `dd::ui::CompactScope`; the rest uses the theme's spacing.

## Controls

The layout follows the Unreal Engine 5 viewport.

| Input | Action |
|---|---|
| Right drag | Look around. |
| Right drag + `W` `A` `S` `D`, `Q` `E` | Fly: forward, left, back, right, down, up. |
| Wheel while flying | Fly speed. |
| `Alt` + left drag | Orbit the target. |
| `Alt` + right drag | Dolly. |
| Middle drag | Pan. |
| Wheel | Zoom. |
| `F` | Focus the selected item. |
| Left click | Select an item. A click on nothing clears the selection. |
| `Q`, `W`, `E` | Select, Translate, Rotate. |
| `Escape` or right click during a gizmo drag | Cancel the drag. |
| `Delete` | Delete the selected item. A right click on an Outliner row also offers it. |
| `Ctrl+Z`, `Ctrl+Y` | Undo, redo. |

A gizmo drag previews live and commits one undo step on release. Shortcuts stop while a text field has the keyboard.
There is no scale gizmo (`R`) and no snapping.

A click on a Place tile spawns an item on the ground under the camera target. A drag from the tile onto the 3D view
places the item under the pointer.

**Save view** and **Load view** (File menu) store the camera pose and the time of day, not the level. The time of day has no
visual effect yet.

## Rendering

`SvarogGraph` declares the Loom graph:

1. Screen images: `RGBA16Float` color (AP1 scene linear) and `Depth32Float` (reverse Z).
2. The sequence `Svarog.World`: the ground grid, then one instanced indirect draw for each shape
   (`SvarogScene.slang`).
3. The ColorPipe composite, after the world sequence's anchor.
4. The ImGui pass. The gizmo draws in the ImGui background list.

The CPU writes the instances, the camera and the draw arguments into `CpuAccess::Upload` buffers each frame
(`WriteScene`). Each shape holds at most 1024 instances. Positions are camera relative.

The scene image covers the whole window, behind the panels. `SvarogViewport::SetViewRect` gives the area that no
panel covers (`EditorShell::CentralRect`): the camera, the picking and the gizmo use its size and origin, and
`BuildScene` scales and shifts clip space so that the camera's frame lands on it. The area behind the scene has the
theme's `Backdrop` color, drawn by the first pass of `Svarog.World`.

## Files

| File | Holds |
|---|---|
| `main.cpp` | Boot and the frame loop. Input and time collect until the renderer is ready for a frame. |
| `SvarogApp` | The project, the panels, shortcuts, and save and load of the world state. |
| `SvarogViewport` | Level lowering, camera update, picking, gizmo events, drag and drop, and the frame's scene data. |
| `SvarogCamera` | The UE5 controls over `ocean_camera`'s `ArcballCamera` and `ArcballController`. |
| `SvarogGizmo` | Translate and rotate handles. |
| `SvarogMeshes` | The unit shapes and the grid, and the ray-triangle test that picking uses. |
| `SvarogGraph`, `SvarogScene.slang` | The graph and its shaders. |

`svarog_camera_tests` drives `SvarogCamera` with scripted buttons, keys and mouse motion, with no window.
