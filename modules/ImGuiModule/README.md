# ImGuiModule

Dear ImGui (`third_party/imgui`, `v1.93.1-docking`) for DiamondDogs. Two libraries:

| Target | Holds |
|---|---|
| `imgui_module` | The ImGui context, `imgui_impl_glfw`, fonts and docking, and the official renderer `imgui_impl_vulkan`. |
| `imgui_loom` | `imgui_loom::Renderer`: ImGui's renderer backend on Loom (`loom/`, `shaders/ImGuiDraw.slang`). It depends on `loom_vulkan`; `imgui_module` does not. |

`ImGuiModuleCreateInfo::Renderer` selects the renderer. `OfficialVulkan` (the default) keeps the old path:
`Render(cmd)` records the draws inside the caller's dynamic rendering. `Loom` skips `imgui_impl_vulkan`, and
`EndFrame()` returns the `ImDrawData` for `imgui_loom::Renderer::Update`.

## Fonts

`imgui_module` builds `imgui_freetype` (`IMGUI_ENABLE_FREETYPE`, FreeType 2.13.3 in `third_party/freetype`) with
FreeType's default hinting. ImGui 1.92 fonts are dynamic: one `ImFont` per face, and the size comes with
`PushFont(font, size)`. `ImGuiFontSet` holds five faces:

| Face | File | Use |
|---|---|---|
| `Light` | `InriaSansTab-Light.bin` | Panel titles, notes |
| `Regular` | `InriaSansTab-Regular.bin` | Body, rows, values, the log (the default font) |
| `Bold` | `InriaSansTab-Bold.bin` | Rare emphasis |
| `Caption` | `InriaSansTab-Regular.bin` | Caps captions, with +0.75 px tracking (`GlyphExtraAdvanceX` is in pixels and does not scale with the size) |
| `Hero` | `SairaTab-Medium.bin` | Hero numbers only |

EditorUi maps its text roles to these faces (`dd::ui::ResolveFont`). The `.bin` files are tabular builds of Inria
Sans (OFL, `InriaSans-OFL.txt`) and Saira (OFL, `Saira-OFL.txt`).

Inria Sans has no Greek. `LoadFace` merges U+0370 to U+03FF from `Greek/Greek-{Light,Regular,Bold}.ttf` into the
matching face with `MergeMode`, so labels can show γ, σ, ω, λ and Δ. A missing file is skipped. The Hero face gets
no Greek. The Greek files are Source Sans 3 (release 3.052R) by Paul D. Hunt for Adobe, under the SIL Open Font
License 1.1 (`Greek/SourceSans3-OFL.txt`). "Source" is a Reserved Font Name: the files are renamed, not modified.
Do not change their glyphs under the name "Source".

## Docking and the layout file

`ImGuiConfigFlags_DockingEnable` is on. Multi-viewports are off. `ImGuiModuleCreateInfo::IniFilePath` sets
`io.IniFilename`; an empty path means no file. OceanFft passes
`foundation::io::UserConfigDirectory("OceanFft") / "imgui.ini"` (`%LOCALAPPDATA%\DiamondDogs\OceanFft`).
`imgui_module` sets no `ImGuiStyle`: EditorUi's `ApplyImGuiTheme` is the only style writer.

## The Loom backend

Why: the UI goes through Loom like every other pass. No Record callback has to be kept apart from the graph, and the
UI needs no special case in the color pipe.

### The graph

- `AddDrawPass` declares the imports, the sampler and one draw pass. The pass draws into an RGBA8 UNORM UI image that
  the app declares. It clears the image to transparent black and blends each draw over it (`AlphaBlend`, the same
  blend as `imgui_impl_vulkan`). So the image holds premultiplied color, in the encoded (sRGB) values, which is what
  ImGui's anti-aliasing and text weight expect.
- `AddCompositePass` is for an app with no composite of its own (ImGuiTest). It writes `ui + background * (1 - ui.a)`
  into a frame target. The shader blends, not the blend unit: Loom counts a blended color attachment as a read, and a
  read of a frame target before any write is LM503.
- The draw is one indexed `DrawIndirectCount` (uint16 indices). Each `ImDrawCmd` is one indirect draw.
  `vertexOffset` is the command's vertex offset, and `firstInstance` is its index in the command buffer. The shader
  reads the command (clip rect, texture slot) through `SV_VulkanInstanceID`.
- The scissor is a fragment discard against the command's integer clip rect. The rect is the one that
  `imgui_impl_vulkan` gives `vkCmdSetScissor`, so the same pixels pass.

### Device needs

- `DrawIndirectCount`.
- `VkPhysicalDeviceFeatures.drawIndirectFirstInstance` (`imgui_loom::k_DrawIndirectFirstInstanceFeature`). Without it
  the spec requires `firstInstance` to be 0. The driver on this laptop then read it as 0, and every draw takes command 0's
  clip rect: the first run drew only the window that command 0 belonged to.
- Shader objects (Loom).

### Slang traps

- Use `SV_VulkanVertexID` and `SV_VulkanInstanceID`. Slang lowers `SV_VertexID` to `gl_VertexIndex - gl_BaseVertex`
  and `SV_InstanceID` to `gl_InstanceIndex - gl_BaseInstance` (the HLSL meaning), so `vertexOffset` and
  `firstInstance` are lost. With `SV_VertexID`, each draw list after the first read the first list's vertices.
- Loom's viewport has y up (a negative height). `Update` sets `scale.y = -2 / height` and
  `translate.y = 1 - pos.y * scale.y`, so ImGui's top row maps to +1.

### Textures (the 1.92 protocol, `ImGuiBackendFlags_RendererHasTextures`)

- The draw binds a `Texture2D[64]` array through Loom's `BindArray`. Slot i is the imported key `ImGui.Texture.NN`;
  `ImTextureID` is i + 1, because 0 is `ImTextureID_Invalid` (`UiTextureHandle`, `ToImTextureID`). A slot with no
  image takes the filler, a 1x1 transparent image, and does not stop the pass.
- **Images of the application:** `DrawPassInfo::AppImages` puts images of the application's own graph into the last slots, and `AppTexture(i)` is the handle for `ImGui::Image`. Loom orders the passes that write them before the UI pass, so nobody waits by hand. Give `Renderer` the same count. For many small pictures, use one atlas: there are 64 slots, and ImGui needs some.
- WantCreate: `CreateImage` with the pixels, then `Supply` the future. Loom waits for the upload's ticket before the
  first submit that reads the image. The main thread never waits.
- WantUpdates: each rectangle is packed tightly and sent with `SetImageData`. The transfer waits for `LastSubmit()`
  (a submit may still read the image). When the update is submitted (`Completion().Submitted`), `BeforeTick` supplies the image again
  with its ticket as the supplier wait. A ticket alone is not enough: Loom drops a wait on work that is not submitted, and the
  draw then races with the upload (`--stress` reported `SYNC-HAZARD-WRITE-RACING-WRITE` in about half of its runs). The draw is not triggered while an update is pending, so no submit reads the
  image while the transfer writes it.
- WantDestroy: the key takes the filler first, then `DestroyResource(image, LastSubmit())`.
- The design said a staging ring and `CopyBufferToImageRegions`. `SetImageData` stages inside the context, so the
  backend needs no staging buffers of its own. Change it if profiles show the context's staging as a cost.

### The buffer ring

Three sets of host-visible buffers (vertices, indices, commands, and the indirect buffer: the count at byte 0, the
draws from byte 16). `Update` writes the next set and supplies it with `ReferenceResource`. A set is used again only
after the graph timeline passes the last submit that could read it (`vkGetSemaphoreCounterValue`, no wait). A frame
that does not fit drops, and the set grows by half. The commands and the indirect buffer are fixed at
`k_MaxDraws` (8192) draws, because Loom bakes `max_draws` at build time. A frame with more draws drops the rest and
prints once.

The memory is `CPUToGPU` with sequential writes. The backend does not flush: it assumes host-coherent memory, which
every desktop GPU gives for that memory type. ResourceContext has no flush call today.

### The UI rate

The draw pass is `OnTrigger`, and the UI image is `Persistent`. `ReadyForFrame` is true only after the last UI draw
ran and the next set is free. Between UI frames the composite reads the image that is there, and ImGui costs nothing.
The app decides when to start a UI frame; ImGuiTest starts one whenever it is ready.

### UI ticks (`UiTickPolicy.hpp`)

A UI tick is one ImGui frame and one UI draw. `UiTickPolicy` decides, once per app frame, whether one runs:

- At once on input: `ImGuiModule::HasPendingInput` is true when input waits (`FeedInput` received events when
  `InstallInputCallbacks` is false, or the GLFW callbacks queued an event when it is true) or the window size is not
  the last frame's size.
- At 60 Hz while something animates: the last tick had an active item or a moving window
  (`ImGuiModule::IsInteracting`), or the app says a value changed.
- At 4 Hz otherwise (idle), counted from the last tick of any kind.
- Forced when the app asks: a capture waits, a dropped UI frame (a buffer set grew, `Update` returned false), or the
  UI was hidden or shown.

### Single-ingress input (`FeedInput` and `CaptureState`)

Apps that assemble input through `InputSystem` set `ImGuiModuleCreateInfo::InstallInputCallbacks = false` and call
`FeedInput(frame)` each frame before `BeginFrame`. `FeedInput` forwards `frame.Events()` in arrival order into
`ImGuiIO`, scales framebuffer coordinates by `DisplayFramebufferScale`, negates `WheelX` to match ImGui's horizontal
wheel sign, and tracks one active touch/pen pointer at a time (dropping hover state on touch release or cancel).

After `BeginFrame`, call `CaptureState()` to read ImGui's capture flags (`Keyboard` when `WantCaptureKeyboard`,
`Mouse | Touch` when `WantCaptureMouse`) and pass them to `input::FrameAssembler::SetCapture`.

`Decide` changes nothing, and `MarkFrame` records the tick. A frame where `ReadyForFrame` is false decides nothing,
so the signals wait (the input queue and the size stay as they are until a `BeginFrame`). The header has no ImGui, so
`imgui_module_tests` tests the rule with no window. An app that runs ImGui only on ticks must not read
`ImGuiIO::Framerate` or `DeltaTime` as the frame rate: they measure ticks. OceanFft gives its banner the frame time.

Known limit: a tooltip waits for ImGui's hover delay, and at 4 Hz it shows up to 250 ms late.

### Lifetime

Make the renderer after the graph. At shutdown: wait for the device to be idle, destroy the renderer, then the graph.
The destructor does not wait for its destroys: a destroy also waits for the pending value that the graph last gave
`ResourceContext::Tick`, and no submit signals that value after the last frame, so a wait would never end.

### Proof

`ImGuiTest --backend=official|loom --capture=N` writes `imgui_official.png` or `imgui_loom.png` at frame N, with text
that does not change. From ImGui frame 30 the test adds a 31 px line, so ImGui bakes new glyphs into the existing atlas
and the Loom run must do at least one texture update (it fails otherwise).

`--stress` adds a window from ImGui frame 40 with glyphs at 96 sizes (the atlas grows: ImGui makes a larger texture and
destroys the old one) and 20000 small rectangles (the buffer set grows). The Loom run fails unless both paths ran.
Result (2026-12-24): 7 destroys, 3 set growths, no validation message; against the official backend, max 3 code values,
in 63 pixels of the resize grip, where two translucent layers stack. The Loom path rounds each layer to the RGBA8 UI
image before the composite, and the official path in ImGuiTest blends into the float swapchain. A planted fault (no
filler supplied before the destroy) gave `VUID-VkImageMemoryBarrier2-image-parameter` and a crash.
