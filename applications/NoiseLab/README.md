# NoiseLab

The noise graph editor: nodes on a canvas, each with a live picture of its result. It is the first application on `GraphDocument`, on `cc`, and on EditorUi's `NodeCanvas`.

## Parts

| File | What |
|---|---|
| `src/main.cpp` | The boot, the frame, the options. |
| `src/DocumentCanvas.*` | Joins the document to the canvas: describes the nodes, and makes the edits that the canvas asks for. |
| `src/PreviewAtlas.*` | A small picture of each result, in one image of 16 x 8 tiles. |
| `src/LabGraph.*` | The render graph: the previews, the UI into its own image, ColorPipe's composite onto the screen. |
| `src/StarterGraph.*` | The graph that the app opens with. |
| `src/RandomEdits.*` | The edits of `--edits`. |
| `assets/shaders/compute/NoiseLab/FieldPreview.slang` | Makes up to 8 pictures in one dispatch. |

## A frame

`LiveGraph::Update` -> `Scheduler::Tick` -> `GpuBatch::Tick` -> `ResourceContext::Tick` -> `PreviewAtlas::Update` -> the UI, if it has a reason to draw -> `Graph::Tick`.

- **The UI goes through ColorPipe,** as in OceanFft. A UI that is drawn straight to a linear swapchain is much too bright.
- **The UI draws only on input, on a new picture, or four times a second.** The loop runs at 120 frames a second at most.

## Images that cc can free

The previews read `cc`'s images, and `cc` can free an image in any frame. Three rules make that safe:

1. The app makes its own graph before the `GpuBatch`. `ResourceContext` waits for four timelines at most, and Loom registers one for each graph.
2. The app reports the pending value of its graph to `ResourceContext::Tick`, so a destroy waits for the previews.
3. `PreviewAtlas::Update` runs after `cc`'s tick and before the graph's tick. It takes back each read of an image that its node no longer shows.

The previews bind the images as storage, because `cc` expects them in `GENERAL`.

## Options

| Option | What |
|---|---|
| `--frames=N` | Ends after N frames. |
| `--capture=<name>` | Writes `captures/<name>.png` when every picture is ready. |
| `--paper-white=<nits>` | The white of the UI. At 80, the colors of a capture are the ones of the theme. |
| `--extent=<x>` | The width of the area that the noise covers. |
| `--edits=N` | N random edits with no cache, then undoes all of them. |

**The test:** a capture after `--edits=200 --extent=6` must equal a capture with `--extent=6` alone, in every pixel, with no validation message. Planted faults: a picture that never changes, and a read of a freed image (it needs a slow GPU to show). Not proven by a fault: rule 2.

## Not Yet

- Adding nodes and editing their values, save and load.
- The previews show -1 as black and 1 as white. A result outside of that, such as the distances of `Cellular`, is cut off.
- 128 pictures at most. Every complete node runs, also outside of the view.
