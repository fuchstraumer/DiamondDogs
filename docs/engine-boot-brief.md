# Engine boot: device requirements from content (design brief)

Written 2026-11-10 by the Loom render graph agent, for the RhiSystem hub agent and the author. The author owns this
design. This brief gives the facts, the problem and a proposal. It does not decide anything. Read `CLAUDE.md`, `working-relationship.md`,
and `.github/copilot-instructions.md` for initial orientation in this repository. Create a new doc - `rhi-agent.md`
in the docs subfolder for yourself. Look to the other `[system]-agent.md` named docs for style guidelines on how to
use this - it is a place for you to leave notes, progress reports, open questions, and other information specific
to your work. Modules are delegated to agents, where you work cooperatively with the author - but within the bounds
of that module, the codebase and architecture are yours. Feel free to suggest restructurings or radical refactorings
if you believe it beneficial or worthy (recall from the `working-relationship` docs that I am willing to accept
pushback or corrections, and that I may also offer pushback or corrections in turn: this is a two-way street).

## 1. The goal (the author's words, 2026-11-10)

Load the shader bundles, and the other content that does not need the GPU, **before** the device exists. The
manifests then say which capabilities, extensions and features the device needs. Take the union with what the
config asks for, and create the device from that union. This is one reason Lodestone exists: to automate the device
requirements and the limits from the input content and shaders. The limits matter most on the web. The
`ExtensionWrangler` already does part of the engine side. The work now is to use it better and to trim what the
driver gets.

## 2. Today (checked in the code, 2026-11-10)

- **Each app creates `RhiSystem` first.** `applications/OceanFft/main.cpp` fills `rhi::RhiSystemCreateInfo` with
  hard-coded lists, then creates `RhiSystem`, then the window:
  - instance: `VK_EXT_debug_utils`, `VK_KHR_surface`, `VK_KHR_win32_surface`, `VK_KHR_get_surface_capabilities2`,
    `VK_EXT_swapchain_colorspace`
  - device: `VK_KHR_swapchain`, `VK_EXT_shader_object`

  The surface extensions are PlatformSystem's need, and `VK_EXT_shader_object` is the need of the shader path. The
  app knows both only by convention.
- **Every supported feature is enabled.** `ExtensionWrangler::GetExtensionFeatures`
  (`modules/RhiSystem/src/core/ExtensionWrangler.cpp`, about line 438) builds the feature chain (the 1.1 to 1.4
  structs, then one struct for each extension), fills it with `vkGetPhysicalDeviceFeatures2`, and the device is
  created with that chain unchanged. So each feature that the device supports is on, `robustBufferAccess` included.
  `modules/RhiSystem/src/main.cpp` has the same pattern, with a comment that says so.
- **`RhiSystemCreateInfo`** has `Required*` and `Requested*` lists for instance and device extensions, and no
  feature list. `RhiSystem(const char* cfg_file_path)` reads the same lists from JSON (`gatherDeviceExtensions`).
- **`ShaderLibrary::Open` needs no device.** Only `CreateProgram` takes a `DeviceHandle`. The device-free half is
  `rhi::ShaderBundle` (`Open(path, profile)`, `FromBytes(bytes, profile)`). So step 1 below can open the bundles
  today, with no code change. (Note: `ShaderLibrary::Open` has a default argument, `profile_name = "spirv"`. The
  author does not want default arguments.)
- **OceanFft opens two bundles** (`ocean_fft_shaders` and `color_pipe_shaders`), because a cook takes one policy
  file. Request C18 in `Lodestone/docs/diamonddogs-requests.md` asks for more than one. Boot must take a list of
  bundles in either case.

## 3. Why this is also a correctness fix

Loom's Resolve stage asks Lodestone to filter the variants by the device:
`ManifestQueryBuilder::ForDevice(supports, user, limits)`. `supports` is a function that answers, for one name, "can
this device run code that declares this capability".

If `supports` reads the **physical** device, and the device was created with a smaller set **enabled**, Loom can
select a variant that needs a capability that is off. The result is a validation error and no named error. Today
the gap is hidden, because everything supported is enabled.

**Rule: `supports` must answer from the enabled set.** With the boot order below, the enabled set is computed from
the same manifests, so the two agree by construction.

## 4. What the manifest gives (Lodestone client headers, at `790e60e`)

- `EnvironmentView::CapabilityNames()`: the string indices of each SPIR-V capability and extension name that the
  module's code declares (the WGSL `enable` names on `wgsl`).
- `EntryPointInstanceView::RequiredCapabilities()`: a mask over those names, for one entry point instance (one entry
  point of one variant). Also `RequiresCapability(index)`.
- `EntryPointInstanceView::WorkgroupMemoryBytes()` and the workgroup size; `Fit(supported, limits)` gives a
  `DeviceFit` with the first reason (`MissingCapability`, `WorkgroupMemory`, `Invocations`, `WorkgroupSize`,
  `PushConstants`).
- `EnvironmentView::HasCodeFacts()`: false when the cook did not read these facts. A normal cook reads them.
- `EnvironmentView::MakeDeviceCapabilities(supports, user, masks)`: turns a `supports` function into a mask.
- `client/include/VulkanCapabilityTable.hpp` (generated from `vk.xml`):
  - `FindCapability(name)` gives a `CapabilityEntry`;
  - `EnablesOf(entry)` gives its `CapabilityEnable` run;
  - `PrimaryCapabilityName(alias)` maps an alias.

  Each enable is a `Version`, an `Extension`, a `Feature` (struct name and member name, as strings) or a `Property`
  (struct, member, and the value it must hold). **Any one enable of a name is enough.** So the engine chooses which
  enable to turn on.
- `ShaderManifestDevice.hpp`: `CapabilitySupportFn`, `DeviceLimits` (six fields, each 0 rejects any instance with a
  size to compare), `DeviceMismatch`, `DeviceFit`. None of it names a graphics API.

## 5. Proposal: boot as a chain of typed stages

This is the domain transform pipe: each stage is a function of the previous stage's output.

1. **Content.** Read the config, open every shader bundle (`ShaderBundle` or `ShaderLibrary::Open`), and load the
   other content that does not need the GPU. No device exists yet.
2. **Requirements.** A pure function from the bundles, the config and each module's contribution (see below) to a
   backend-neutral `DeviceRequirements`:
   - **Required capabilities:** for each entry point, the intersection of `RequiredCapabilities()` over its
     variants. Every variant needs these, so a device without one cannot run the entry point at all.
   - **Wanted capabilities:** the union minus that intersection. These come from capability axes, for example
     `IFFT_USE_WAVE_OPS`. Lodestone's capability axis check proves that the off path needs a subset of the on path.
   - **Limits:** the maximum over the instances of workgroup memory, invocations, workgroup size and push constant
     bytes.
   - Instance and device extensions from the config and the module contributions, each required or wanted.
3. **Device** (per backend). Choose the physical device that meets every required item, and report a named error
   when none does. The error names the module, the entry point and the capability. Then create the device, with:
   - for each required name: one enable, which must be supported;
   - for each wanted name: one supported enable, when there is one;
   - the feature structs zeroed, and only the chosen members set.

   The output holds the device and an **enabled set**, plus a `supports` function over that set and a filled
   `DeviceLimits` (read from the device properties). Loom's Resolve takes these two.
4. **GPU systems.** `ResourceContext`, the shader programs, Loom's Compile, the swapchain, and so on.

**Module contributions are data, not callbacks.** For example, PlatformSystem contributes its surface extensions,
ImGuiModule its extensions, ColorPipe its bundle. The types enforce the order: no device without requirements, and
no Compile without a device's enabled set. Unreal's `LoadingPhase` and `StartupModule` give an order by name and
priority, and the known failure is an order bug hidden in a global. Typed stages avoid that. If modules inside one
stage need an order among themselves later, that is a dependency DAG (Kahn's algorithm). Wait for a real third case
before you build a registry.

**The backend split** falls out of this. Stages 1, 2 and 4 are shared, and only stage 3 is per backend. A
`WebRhiSystem` (or however the author names it) implements stage 3 with the WebGPU adapter. On WebGPU, features and
`requiredLimits` are given at `requestDevice`, and the default limits are low. So the limits from stage 2 are a
request there, not only a filter. On Vulkan, limits are only read.

## 6. Engine-side work this implies

- **A table from feature names to storage.** The capability table names a feature as a struct name and a member name
  (strings). To set one member, the engine needs the struct's `sType` and the member's offset.
  `GenerateExtensionAndFeatureHeaders.py` already reads `vk.xml` and writes the extension and feature tables, so it
  can also write a (struct name, member name) to (`sType`, offset) table. This is the piece the wrangler is missing.
- **The choice of enable.** A name with several enables (a core version, or a feature in a core struct, or an
  extension) needs a rule. The suggested order: a `Version` the device has; then a `Feature` in a core struct; then an
  extension's feature; then a `Property` check, which enables nothing and only tests.
- **Zeroed feature structs.** Today's chain is filled by the query. Keep the query for "supported", and build a second
  chain for "enabled".
- **The `supports` function** for Loom: a lookup in the enabled set, after `PrimaryCapabilityName`. It is a few lines
  once the set exists.
- **`DeviceLimits`** from `VkPhysicalDeviceProperties::limits` (`maxComputeSharedMemorySize`,
  `maxComputeWorkGroupInvocations`, `maxComputeWorkGroupSize[3]`, `maxPushConstantsSize`).
- **The app entry points** (`main.cpp` in OceanFft and the test executables) stop listing extensions by hand,
  except for the app's own needs.

## 7. What Loom needs from this, and when

Loom's Resolve takes `lodestone::manifest::CapabilitySupportFn`, its `void* user`, and a `DeviceLimits`. Its unit
tests use a fake table (supports all, supports none, a named set), so Resolve does not wait for this work. Loom needs
the real one only when an app compiles a graph on a real device.

Capability axes still need a choice after the filter (Lodestone request R3, and C19 in the requests file): on a
device where a wanted capability is enabled, both values of its axis survive `ForDevice`. Loom's rule is "prefer the
capable value when it is enabled". That is the same policy as "wanted" in stage 2. A config switch that forces the
off path lets the author validate the fallback variants on her own machine.

## 8. Questions for the author

1. Is the requirement set computed over every entry point in the loaded bundles (simple, a superset), or only over
   the entry points that a graph uses (exact, but it needs the graph before the device)? Suggested: every entry
   point, because the bundles are per renderer.
2. Does a module contribute through a plain struct that the app gathers by hand, or through a registry? Suggested:
   a plain struct until a third consumer exists.
3. Where does `DeviceRequirements` live? It is backend-neutral, so not in the Vulkan code. RhiSystem today is all
   Vulkan.
4. Measure before claiming a speed gain from fewer features. The certain gains are correctness and named errors at
   boot.
