# NoiseLab

The noise graph editor: nodes on a canvas, each with a live picture of its result, and a panel with the values of the selected node. It is the first application on `GraphDocument`, on `cc`, and on EditorUi's `NodeCanvas`.

## Parts

| File | What |
|---|---|
| `src/main.cpp`, `src/LabBoot.*` | Boot sequence and CLI options. |
| `src/LabApp.*` | Frame loop, window layout, and native file picker integration. |
| `src/FileCommands.*` | Headless file command state machine (`New`, `Open`, `Save`, `SaveAs`, `Quit`) and crash-recovery prompts. |
| `src/FileBar.*` | Top file bar UI, modal prompt rendering, and file keyboard shortcuts. |
| `src/ScreenCapture.*` | Writes the `--capture` screenshot PNG. |
| `src/DocumentCanvas.*` | Joins the document to the canvas: describes the nodes, makes the edits that the canvas asks for, and has the menu that adds nodes. |
| `src/NodeInsert.*` | Adds a node and connects it to a loose wire, as one undo step. |
| `src/InspectorPanel.*` | The panel: the selected node, or the area of the graph when nothing is selected. |
| `src/ParameterEdits.*` | Makes the edits that the Inspector proposes. A drag is one undo step. |
| `src/PointLists.*` | Puts a new point of a curve or terrace into the widest gap, so the list stays in order. |
| `src/PreviewAtlas.*` | A small picture of each result, in one image of 16 x 8 tiles. |
| `src/LabGraph.*` | The render graph: the previews, the UI into its own image, ColorPipe's composite onto the screen. |
| `src/StarterGraph.*` | The graph that the app opens with. |
| `src/RandomEdits.*` | The edits of `--edits`. |
| `assets/shaders/compute/NoiseLab/FieldPreview.slang` | Makes up to 8 pictures in one dispatch. |

## A frame

`LiveGraph::Update` -> `Scheduler::Tick` -> `GpuBatch::Tick` -> `ResourceContext::Tick` -> `PreviewAtlas::Update` -> the UI, if it has a reason to draw -> `Graph::Tick`.

- **The UI goes through ColorPipe,** as in OceanFft. A UI that is drawn straight to a linear swapchain is much too bright.
- **The UI draws only on input, on a new picture, or four times a second.** The loop runs at 120 frames a second at most.

## Edits

- **Only one step can be open.** `ParameterEdits` opens a step at the first preview of a drag. Every other edit calls `ParameterEdits::Finish()` first.
- **A step closes when no control of the panel is held,** also without a commit: a control that is no longer drawn sends none.
- **The panel draws before the canvas,** so clicking the canvas first commits a value that is being typed.
- **The menu opens** on a right click on the empty canvas, and when a new wire is dropped there. Then it lists only the kinds that fit, and the new node's pin is aligned to the drop position.

## Files

A graph is one `*.noise.json` file. `modules/GraphDocument/README.md` has the format.

- **Ctrl+N, O, S and Shift+S,** or the bar above the canvas. A dot after the name marks unsaved changes. Undoing back to the saved state clears it.
- **A command waits for two UI frames,** so the panel first commits a value that is being typed. It runs outside of the ImGui frame, because a dialog of the system blocks.
- **New, open and the close button ask** before they replace unsaved work. A run with `--frames` never asks.
- **A file with a damaged part still opens,** as a copy without a name. The original stays as it is, and Save asks for a name.
- **Save asks before it replaces a file that another program changed.**
- **Unsaved work is kept** in `%LOCALAPPDATA%\DiamondDogs\NoiseLab`, at most once a second, and at once when memory is low. After a crash, the next start without `--file` offers it.
- **Call `FrameAssembler::StartFrame()` before `Update()`.** Without it, each frame sends all earlier input to ImGui again, and after 1024 events the window takes no input.

## Images that cc can free

The previews read `cc`'s images, and `cc` can free an image or a program in any frame. Four rules make that safe:

1. The app makes its own graph before the `GpuBatch`. `ResourceContext` waits for four timelines at most, and Loom registers one for each graph.
2. The app reports the pending value of its graph to `ResourceContext::Tick`, so a destroy waits for the previews. This value must be the first one: the context takes only four, and drops the rest.
3. `PreviewAtlas::Update` runs after `cc`'s tick and before the graph's tick. It retracts pending reads of images that their nodes no longer show, and re-supplies images whose wait changed.
4. The app registers its graph with `GpuBatch::AddReader`, so an evicted program keeps its timeline semaphore until the preview submits that wait on it have completed.

The previews bind the images as storage, because `cc` expects them in `GENERAL`.

## Options

| Option | What |
|---|---|
| `--frames=N` | Ends after N frames. |
| `--capture=<name>` | Writes `captures/<name>.png` when every picture is ready. |
| `--paper-white=<nits>` | The white of the UI. At 80, the colors of a capture are the ones of the theme. |
| `--extent=<x>` | The width of the area that the noise covers. |
| `--select=<title>`, `--add=<kind>`, `--menu` | For captures: selects a node, adds one, opens the menu. |
| `--file=<path>`, `--save=<path>` | Opens a graph at the start; writes it when the run ends. |
| `--recovery=<folder>` | Keeps unsaved work there. A run with `--frames` keeps none without this option. |
| `--edits=N` | N random edits with no cache, then undoes all of them. |

**The test:** a capture after `--edits=200 --extent=6` must equal a capture with `--extent=6` alone, in every pixel, with no validation message. Planted faults: a picture that never changes, and a read of a freed image (it needs a slow GPU to show). Without rule 2, a gate that holds the GPU between the two submits shows a destroyed image view that is in use. The wrong order of the values shows the same, in about one of two runs.

`noise_lab_tests` covers the edits, the panel, the insertion and the file commands with no window.

## Not Yet

- Embeddable dockable panel for hosting inside other apps (plan in `docs/noise-graph-panel-plan.md`, deferred until cross-asset outputs/references exist).
- A list of recent files.
- A typed value stops at the end of its slider if the parameter has no range of its own.
- The previews show -1 as black and 1 as white. A result outside of that, such as the distances of `Cellular`, is cut off.
- 128 pictures at most. Every complete node runs, also outside of the view.
