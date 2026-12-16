# ImGuiModule

Dear ImGui (`third_party/imgui`, `v1.93.1-docking`) for DiamondDogs. Two libraries:

| Target | Holds |
|---|---|
| `imgui_module` | The ImGui context, `imgui_impl_glfw`, fonts and themes, and the official renderer `imgui_impl_vulkan`. |
| `imgui_loom` | `imgui_loom::Renderer`: ImGui's renderer backend on Loom (`loom/`, `shaders/ImGuiDraw.slang`). It depends on `loom_vulkan`; `imgui_module` does not. |

`ImGuiModuleCreateInfo::Renderer` selects the renderer. `OfficialVulkan` (the default) keeps the old path:
`Render(cmd)` records the draws inside the caller's dynamic rendering. `Loom` skips `imgui_impl_vulkan`, and
`EndFrame()` returns the `ImDrawData` for `imgui_loom::Renderer::Update`.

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
- WantCreate: `CreateImage` with the pixels, then `Supply` the future. Loom waits for the upload's ticket before the
  first submit that reads the image. The main thread never waits.
- WantUpdates: each rectangle is packed tightly and sent with `SetImageData`. The transfer waits for `LastSubmit()`
  (a submit may still read the image). When the update's future has its ticket, `BeforeTick` supplies the image again
  with that ticket as the supplier wait. The draw is not triggered while an update is pending, so no submit reads the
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
The app decides when to start a UI frame (input, animation, an idle cap); ImGuiTest starts one whenever it is ready.

### Lifetime

Make the renderer after the graph. At shutdown: wait for the device to be idle, destroy the renderer, then the graph.
The destructor does not wait for its destroys: a destroy also waits for the pending value that the graph last gave
`ResourceContext::Tick`, and no submit signals that value after the last frame, so a wait would never end.

### Proof

`ImGuiTest --backend=official|loom --capture=N` writes `imgui_official.png` or `imgui_loom.png` at frame N, with text
that does not change. From ImGui frame 30 the test adds a 31 px line, so ImGui bakes new glyphs into the existing atlas
and the Loom run must do at least one texture update (it fails otherwise).
