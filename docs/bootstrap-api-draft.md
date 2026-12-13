# `bootstrap`: API draft for review

Written 2026-11-11 by the RhiSystem agent, for the author's review. Nothing here is code yet. The decisions it builds
on are in `docs/rhi-agent.md`, section 4. The device-requirements part comes from `docs/engine-boot-brief.md`.

Each section ends with the questions it raises. Section 13 collects them.

## 1. The shape in one picture

```
LaunchStage ──> CoreStage ──> ContentStage ──> WindowStage? ──> DeviceRequirements ──> DeviceStage ──> GpuStage
 arguments       Scheduler      shader bundles   GLFW window      (plain data,           instance,        ResourceContext,
 config file     core modules   device-free      (optional)        a pure function)      surface,         swapchain,
 profile                        content                                                  device           GPU modules
 module list

 \_____________ bootstrap (no RHI) _____________/ \____________________ bootstrap_vulkan ____________________/
```

- A cooker console uses `LaunchStage` and `CoreStage`, and stops. It links `bootstrap` only, so no RHI code is in
  the executable.
- OceanFft uses every stage.
- A headless GPU test (`ComputeManifestTest`) skips `WindowStage`.

## 2. Targets

| Target | Depends on | Contains |
|---|---|---|
| `bootstrap` | `foundation`, `shader_bundle` | `LaunchStage`, `CoreStage`, `ContentStage`, the module descriptor, `BootResult`, `DeviceRequirements` and the function that gathers them. |
| `shader_bundle` (new) | `foundation`, `lodestone::client_library` | `rhi::ShaderBundle`, moved out of `rhi_system` unchanged. |
| `bootstrap_vulkan` | `bootstrap`, `rhi_system`, `platform_system`, `rhi_resources` | `WindowStage`, `DeviceStage`, `GpuStage`. |

**A change from what you approved.** I proposed a separate target for `DeviceRequirements`, which RhiSystem would
depend on. While I drafted this, I found a simpler placement. `rhi_system` does not need the type. `bootstrap_vulkan`
translates it into RhiSystem's own create info. So `DeviceRequirements` goes in `bootstrap`, and `rhi_system` never
depends on any `bootstrap` target. Your constraints still hold: the type is backend-neutral, it is not in Vulkan code,
and the cooker does not link the RHI.

**Why `ShaderBundle` moves.** `ContentStage` opens bundles before a device exists. `ShaderBundle` already names no
Vulkan type, but it lives in `rhi_system`. If it stays there, `bootstrap` must link the RHI to open a bundle. A WebGPU
backend reads the same bundles (the `wgsl` profile), so the type is backend-neutral anyway. `ShaderLibrary` stays in
`rhi_system`, because `CreateProgram` makes Vulkan objects.

**The cost:** the cooker links the Lodestone client library through `shader_bundle`. It contains no GPU code. If you
want the cooker to have no Lodestone client either, `ContentStage` moves to `bootstrap_content`, and that adds one
more target.

## 3. Stages are objects that are built in place

Every stage follows one pattern:

```cpp
bootstrap::CoreStage core;
const bootstrap::BootResult started = core.Start(launch);
```

- A stage is constructed empty, and `Start` returns a `BootResult`. Constructors cannot fail without exceptions,
  which is why `Start` exists.
- A stage cannot be copied or moved. Later stages store references into earlier ones. `foundation::Scheduler` is
  already non-movable, because awaiters store its address.
- `Start` takes the earlier stages as `const&` parameters. So the parameter list states the order, and the compiler
  enforces it: no `DeviceStage::Start` without a `DeviceRequirements`, and no `GpuStage::Start` without a started
  `DeviceStage`.
- `Stop()` destroys what `Start` made, in reverse order, and the destructor calls it. The app declares the stages as
  locals in `main`, so C++ scope rules give reverse destruction for free.
- `Stop()` followed by `Start(...)` again is the recovery path. On device loss or a GPU switch, stop `GpuStage` and
  `DeviceStage`, and start them again from the same `DeviceRequirements`. A bundle reload stops back to
  `ContentStage`. This draft does not build recovery. The shape only allows it.

Boot runs on the main thread, start to end. No stage adds a lock. Systems may start their own threads
(`ResourceContext` does), as they do today.

**The spine and the modules.** The spine is the fixed chain of systems: the scheduler, the bundles, the window, the
device, `ResourceContext`, the swapchain. Each stage owns its part of the spine as a typed member, with a typed
accessor. Modules are the optional parts that a profile selects: the tool server, ImGui, frame capture, editor
panels. UE makes the renderer a plugin too. That choice is one reason its startup order is so hard to read. We keep
the spine explicit.

Questions:

- **3a.** In-place stages with `Start` and `Stop`, not factories that return `std::unique_ptr`? Recommended: in
  place. That is the same two-phase pattern as `OceanScene::Initialize`, and it needs no heap.

## 4. Results

```cpp
namespace bootstrap
{
    enum class BootResultCode : uint8_t
    {
        Invalid = 0,
        Success = 1,
        // launch: the module list, the profile, the config file
        ConfigUnreadable,
        ConfigInvalid,
        UnknownProfile,
        UnknownModule,
        DuplicateModule,
        ModuleAfterLastStage,
        DependencyNotSelected,
        DependencyNotEarlier,
        // module start
        UndeclaredDependency,
        ModuleStartFailed,
        // content
        BundleNotFound,
        BundleInvalid,
        // device
        InstanceCreateFailed,
        SurfaceCreateFailed,
        NoDeviceMeetsRequirements,
        DeviceCreateFailed,
        // gpu
        SwapchainCreateFailed,
        ResourceContextFailed,
    };

    enum class Stage : uint8_t
    {
        Invalid = 0,
        Launch,
        Core,
        Content,
        Window,
        Device,
        Gpu,
    };

    /** The status of one boot step. A step that yields no value returns this record, with Code set to Success when
     *  the step succeeded. The step fills the fields, and the caller formats them. */
    struct BootResult
    {
        BootResultCode Code{ BootResultCode::Invalid };
        Stage FailedStage{ Stage::Invalid };
        // the descriptor name of the module that failed, or that the failure came from
        std::string_view Module;
        // the item that failed: a capability, an extension, a file path, a module name
        std::string Subject;
        // where the item came from: "bundle/module/entry point" for a capability, a module name for an extension
        std::string Source;
        // the nearest valid names, for UnknownModule and UnknownProfile
        std::vector<std::string> Suggestions;

        [[nodiscard]] bool Succeeded() const noexcept;
    };

    /** @brief Returns a result with Code set to Success, for the step that finished in `stage`. */
    [[nodiscard]] BootResult SuccessIn(Stage stage);
    [[nodiscard]] std::string_view ToString(BootResultCode code) noexcept;
    [[nodiscard]] std::string_view ToString(Stage stage) noexcept;
    /** @brief Returns the failure as one readable paragraph, for the console. */
    [[nodiscard]] std::string FormatFailure(const BootResult& failure);
}
```

- This follows `agent::ToolResult`, with no `std::expected<void, E>`.
- `Module` is a `string_view` because every descriptor name is a `constexpr` literal. `Subject` and `Source` are
  owned strings, because a failure can outlive the bundle that the name came from.
- The step fills the fields and never formats a string. `FormatFailure` is the sink, the same split as Lodestone's
  diagnostics.

The brief's example failure would look like this:

```
boot failed in Device: NoDeviceMeetsRequirements
  capability: GroupNonUniformArithmetic
  needed by:  ocean_fft_shaders/OceanIfft/IfftRows (every variant)
  best device: NVIDIA GeForce RTX 4080 (no enable of this capability is supported)
```

## 5. Modules

### 5.1 The descriptor

```cpp
namespace bootstrap
{
    struct CoreStartContext;
    struct GpuStartContext;
    struct ModuleInstance;

    using CoreStartFn = BootResult (*)(const CoreStartContext& context, ModuleInstance& instance);
    using GpuStartFn = BootResult (*)(const GpuStartContext& context, ModuleInstance& instance);

    /** The extensions, capabilities and bundles that one module needs. Constant data, gathered into the device
     *  requirements before the device exists. */
    struct ModuleNeeds
    {
        std::span<const std::string_view> RequiredInstanceExtensions;
        std::span<const std::string_view> WantedInstanceExtensions;
        std::span<const std::string_view> RequiredDeviceExtensions;
        std::span<const std::string_view> WantedDeviceExtensions;
        // capability names in Lodestone's vocabulary (SPIR-V capability and extension names)
        std::span<const std::string_view> RequiredCapabilities;
        std::span<const std::string_view> WantedCapabilities;
        // file names that ContentStage looks for beside the executable, then in the build tree
        std::span<const BundleRequest> Bundles;
    };

    /** One module that a profile can select. Exactly one start function is set, and that function's context type
     *  decides the stage where the module starts. */
    struct ModuleDescriptor
    {
        std::string_view Name;
        std::span<const std::string_view> DependsOn;
        ModuleNeeds Needs;
        CoreStartFn StartCore{ nullptr };
        GpuStartFn StartGpu{ nullptr };
    };
}
```

- **The stage comes from the type.** `StartCore` receives a `CoreStartContext`, which exposes `LaunchStage` and
  `CoreStage` and nothing later. `StartGpu` receives a `GpuStartContext`, which exposes every stage through `GpuStage`.
  A core module cannot reach the device, because no path to it exists in its context.
- **Two slots, not five.** I see modules that start in Core (the tool server, the content compiler in an editor) and
  modules that start in Gpu (ImGui, frame capture, debug views). I see none that need Content or Device. Add a slot
  when a real module needs one.
- **The needs are data**, as the brief asks. A module that needs a config-dependent extension (HDR metadata only when
  HDR is on) is spine code today. A function slot can wait until a module needs one.
- `CoreStartContext` and `GpuStartContext` are forward-declared here. `bootstrap` defines the core context, and
  `bootstrap_vulkan` defines the GPU context. One executable links one backend, so each type has one definition per
  program. A WebGPU backend defines its own `GpuStartContext`. This is the one subtle point in the draft (5.4).

### 5.2 Where descriptors live

Each module defines its own descriptor, in `include/<Module>Boot.hpp` and `src/<Module>Boot.cpp`:

```cpp
// modules/AgentTools/include/ToolServerBoot.hpp
namespace agent
{
    class ToolServer;

    extern const bootstrap::ModuleKey<ToolServer> k_ToolServerKey;
    extern const bootstrap::ModuleDescriptor k_ToolServerModule;
}
```

The module knows its needs better than any app does. Today OceanFft lists `VK_EXT_shader_object` "by convention",
and that is the brief's main complaint. The cost is that `agent_tools` links `bootstrap`, which is small and
backend-free. `imgui_module` links `bootstrap_vulkan`.

### 5.3 Finding another module

A module that needs another module (an editor panel that needs ImGui) asks its start context, with a typed key:

```cpp
namespace bootstrap
{
    template<typename T>
    struct ModuleKey
    {
        std::string_view Name;
    };

    struct ModuleInstance
    {
        std::string_view Name;
        void* Object{ nullptr };
        void (*Destroy)(void* object){ nullptr };

        template<typename T>
        void Own(const ModuleKey<T>& key, std::unique_ptr<T> object);
    };

    struct GpuStartContext
    {
        // ...stage accessors...

        /** @brief Returns the started module for this key. Fails with UndeclaredDependency when the module that is
         *  starting did not list the key in DependsOn, so DependsOn always states the real dependencies. */
        template<typename T>
        [[nodiscard]] T* Require(const ModuleKey<T>& key, BootResult& result) const;
    };
}
```

```cpp
// modules/ImGuiModule/src/ImGuiBoot.cpp
namespace
{
    bootstrap::BootResult StartImGui(const bootstrap::GpuStartContext& context, bootstrap::ModuleInstance& instance);
    ImGuiModuleCreateInfo MakeImGuiCreateInfo(const bootstrap::GpuStartContext& context);
}

namespace imgui_module
{
    const bootstrap::ModuleKey<ImGuiModule> k_ImGuiKey{ "imgui" };

    // no DependsOn and no Needs: ImGui uses only the spine (window, device, swapchain format)
    const bootstrap::ModuleDescriptor k_ImGuiModule
    {
        .Name = "imgui",
        .StartGpu = &StartImGui,
    };
}

namespace
{
    bootstrap::BootResult StartImGui(const bootstrap::GpuStartContext& context, bootstrap::ModuleInstance& instance)
    {
        const ImGuiModuleCreateInfo createInfo = MakeImGuiCreateInfo(context);
        std::unique_ptr<ImGuiModule> module = std::make_unique<ImGuiModule>(createInfo);

        instance.Own(imgui_module::k_ImGuiKey, std::move(module));
        return bootstrap::SuccessIn(bootstrap::Stage::Gpu);
    }

    ImGuiModuleCreateInfo MakeImGuiCreateInfo(const bootstrap::GpuStartContext& context)
    {
        // ...
    }
}
```

- `Require` works only inside a start function. The contexts exist only while `Start` runs, and nothing global points
  to them. After boot, a system stores the references that it was given, as `OceanScene` does today.
- Type safety comes from the key. `Own` stores the key's name with the object, and `Require` compares names before
  the cast. Each module defines one key in its own header, so `T` matches.
- This is a service locator, but only at the composition root. That is the narrow form of it. UE's form is a global
  that any code can call at any time.

### 5.4 Questions on modules

- **5a.** Descriptors live in their modules (`<Module>Boot.hpp`), not in a separate adapter folder? Recommended: in
  the module.
- **5b.** A selected module whose dependency is not selected: a `DependencyNotSelected` error, or add the dependency
  without a word? Recommended: the error, with the dependency's name. `agent::ToolResult` does not apply its
  suggestions either.
- **5c.** One forward-declared `GpuStartContext` per backend, defined by the linked backend, or a descriptor that is
  a template on the backend? Recommended: the forward declaration. The template makes every module header a
  template. The risk is an ODR violation if one executable links two backends, and CMake can refuse that.

## 6. LaunchStage

```cpp
namespace bootstrap
{
    struct BundleRequest
    {
        std::string_view FileName;
        // the build-tree path, for an executable that runs without the copy beside it
        std::string_view BuildTreePath;
        std::string_view Profile;
    };

    class LaunchStage
    {
    public:
        LaunchStage() noexcept;
        ~LaunchStage();
        LaunchStage(const LaunchStage&) = delete;
        LaunchStage& operator=(const LaunchStage&) = delete;

        /** @brief Reads the arguments and the config file, chooses the profile, and validates the selected modules
         *  against the linked list: every name is known, no name repeats, every dependency is selected and comes
         *  earlier, and no module starts after `last_stage`. */
        [[nodiscard]] BootResult Start(std::span<char* const> arguments,
                                       std::span<const ModuleDescriptor> linked_modules,
                                       Stage last_stage);

        [[nodiscard]] std::span<const std::string_view> Arguments() const noexcept;
        [[nodiscard]] const ConfigDocument& Config() const noexcept;
        /** @brief The selected modules, in list order. */
        [[nodiscard]] std::span<const ModuleDescriptor* const> Selected() const noexcept;
        /** @brief Returns the path beside the executable when the file is there, and `build_tree_path` when not. */
        [[nodiscard]] std::filesystem::path FindBeside(std::string_view file_name,
                                                       std::string_view build_tree_path) const;
    };
}
```

- Every argument is read once, here, before any other system exists. OceanFft's two early scans ("the instance comes
  before the other arguments are parsed") go away.
- `FindBeside` replaces OceanFft's five copies of the `GetModuleFileNameW` search (`FindManifest`,
  `FindColorPipeManifest`, `FindFonts` and the two material folders).
- **Profiles:** `--profile=NAME` selects a list of module names from the config file. With no profile, every linked
  module starts. Profiles are JSON, because the engine already reads JSON and JSON diffs.

```json
{
    "Profiles":
    {
        "demo": [],
        "debug": [ "agent_tools", "imgui", "frame_capture" ],
        "editor": [ "agent_tools", "imgui", "frame_capture", "content_compiler", "noise_graph_editor" ]
    }
}
```

Questions:

- **6a.** Does each stage parse its own config section from `LaunchStage::Config()`, or does `LaunchStage` parse every
  section into typed structs up front? Recommended: each stage parses its own section, once, in its own `Start`. That
  is still the ingestion surface, and `bootstrap` does not need to know every module's config.
- **6b.** Module-specific command-line flags (`--tool-port`) stay with each module's start function, which reads
  `Arguments()`. Do you want a flag registry instead, for one `--help`? Recommended: not now.

## 7. CoreStage and ContentStage

```cpp
namespace bootstrap
{
    class CoreStage
    {
    public:
        [[nodiscard]] BootResult Start(const LaunchStage& launch);
        void Stop();

        [[nodiscard]] foundation::Scheduler& Scheduler() noexcept;
        [[nodiscard]] const LaunchStage& Launch() const noexcept;
    };

    class ContentStage
    {
    public:
        /** @brief Opens every bundle that the app lists and every bundle that a selected module needs. */
        [[nodiscard]] BootResult Start(const CoreStage& core, std::span<const BundleRequest> app_bundles);
        void Stop();

        [[nodiscard]] std::span<const rhi::ShaderBundle> Bundles() const noexcept;
        [[nodiscard]] const rhi::ShaderBundle* FindBundle(std::string_view file_name) const noexcept;
    };
}
```

- `CoreStage` constructs the `Scheduler` on the main thread, so the main thread owns it, as `Scheduler` requires.
  Then it starts every selected module that has `StartCore`.
- `ContentStage` holds the bundles until the app ends. `DeviceRequirements` stores views into them, and Loom's
  Resolve reads them after the device exists.
- Other device-free content (the foam and seabed KTX headers, the fonts) can load here later. This draft only moves
  the bundles.

## 8. DeviceRequirements

```cpp
namespace bootstrap
{
    enum class NeedLevel : uint8_t
    {
        Invalid = 0,
        Required,
        Wanted,
    };

    /** Where one need came from, so that a boot failure names the module, the entry point and the capability. */
    struct NeedSource
    {
        // the module descriptor, or empty for a need that comes from a bundle
        std::string_view Module;
        std::string_view BundleFile;
        std::string_view ShaderModule;
        std::string_view EntryPoint;
    };

    struct Need
    {
        std::string_view Name;
        NeedLevel Level{ NeedLevel::Invalid };
        NeedSource Source;
    };

    /** The union of what the config, the spine and the selected modules need from a device. Plain data with no
     *  graphics API. Every view points into a descriptor (a literal) or into a bundle in ContentStage. */
    struct DeviceRequirements
    {
        std::vector<Need> InstanceExtensions;
        std::vector<Need> DeviceExtensions;
        std::vector<Need> Capabilities;
        // the maximum over every entry point instance. A request on WebGPU, a filter on Vulkan
        lodestone::manifest::DeviceLimits Limits;
    };

    /** @brief Returns the requirements of every entry point in every bundle, plus the needs of the selected modules
     *  and of the spine. Required wins over Wanted for one name. The function reads no device. */
    [[nodiscard]] DeviceRequirements GatherDeviceRequirements(const ContentStage& content,
                                                              std::span<const Need> spine_needs);
}
```

- **Per entry point:** the intersection of `RequiredCapabilities()` over its variants is Required. The union minus
  the intersection is Wanted. This is the brief's rule.
- **Every entry point in every loaded bundle**, which is your answer to the brief's question 1.
- **Duplicates.** One name keeps one entry, at its highest level, and the entry keeps the first Required source. A
  failure names one entry point that needs the capability, and that is enough to act on.
- The function is pure, so `bootstrap_tests` can test it with no GPU, from the bundles that the unit tests cook
  already.
- `spine_needs` comes from `WindowStage` (surface extensions, swapchain) and from the config. Alias names
  (`PrimaryCapabilityName`) are mapped in the Vulkan device stage, because the alias table is in Lodestone's Vulkan
  capability table.

Questions:

- **8a.** Is `NeedSource` at four views per need too heavy? A bundle has hundreds of entry point instances. After the
  deduplication, the vector has one entry per name, so I expect tens of entries. Recommended: keep it.

## 8b. Content needs beyond shaders (open threads, 2026-11-12)

Not needed yet. The author's batch job (Quixel Megascans at the "Raw" quality level) runs until about the end of the
week of 2026-11-12. It writes KTX2 textures (basisu, light compression, layered where the maps allow it) and
meshlets from meshoptimizer, with no quantization and no packed vertex encoding. rclone archives the original
downloads to Google Drive. When the job is done we know the texture formats and the meshlet parameters. This section
keeps the threads until then.

### The shape: every need must hold, and each need has alternatives

A content need is an "any of" list. "This texture class needs BC7, or ASTC 4x4, or ETC2, or RGBA8 as a last resort" is
one need with four alternatives, in preference order. The device must meet every need (AND), and for each need one
alternative is enough (OR). This is not union-find (that answers "are two items in the same set?").

The planner already does this for capabilities: a capability's enables are an OR list, and the passes pick the
cheapest one that holds. The needs do not constrain each other, so the greedy choice per need is correct. That stays
true until one choice limits another one.

### Threads

1. **Texture formats are a new kind of fact.** The feature table has the family bits (`textureCompressionBC`,
   `textureCompressionASTC_LDR`, `textureCompressionETC2` in `VkPhysicalDeviceFeatures`). The support of one format
   for one use (`SAMPLED_IMAGE`, `SAMPLED_IMAGE_FILTER_LINEAR`, transfer destination) comes from
   `vkGetPhysicalDeviceFormatProperties2`, per format and per tiling. The planner reads neither today
   (`PropertyHolds` reads members of property structs only). `ReadFacts` gets a third kind of fact: the format
   properties of only the formats that content names. A format need also enables its family bit. **Check:** does
   validation require the family bit for a format that the format properties report as supported? I do not know.
   Read the spec before relying on either answer.
2. **The plan publishes its choice, and the loader asks RhiSystem.** basisu chooses the transcode target at load time.
   If the loader asks the physical device, it can choose a format that the device was created without. This is the
   same trap as the variant filter (section 4e of `docs/rhi-agent.md`, `SupportsCapability`). So the plan records
   "transcode target: BC7_SRGB", and the loader reads it from RhiSystem. One source of truth for shaders and content.
3. **Meshlets bring limits, not only features.** See the meshlet subsection below.
4. **The score must count Wanted needs.** Today `Score` is the device type plus device-local GiB. With content, a
   device that meets more Wanted needs must win: RGBA8 from a transcode costs 4x the memory of native BC7.
5. **Errors name the asset.** `bootstrap::NeedSource` records the source, but `rhi::DeviceNeed` has only the name and
   the level. bootstrap maps the failed name back to its source, so RhiSystem does not change. `NeedSource` gets a
   field for a content database entry.

API effect: `NeedKind` gets `Format` and `Limit`, and `ContentStage` gets a content database source beside the shader
bundles. No approved API changes.

### Meshlets

**The limit is not the problem.** `VK_EXT_mesh_shader` requires `maxMeshOutputVertices` and
`maxMeshOutputPrimitives` of at least 256 (the spec's required limits; check the table when we write the check). Both
GPUs on this machine report 256 for both (vulkaninfo, 2026-11-12). So a meshlet of 64 vertices and 124 or 126
triangles fits every device that has mesh shaders. The device check is still a Required limit need from the content
database, because it catches a wrong bake (for example 256 vertices and 512 triangles).

**The size is a performance choice, and the vendors differ.** vulkaninfo on this machine:

| | RTX 4080 | AMD Radeon (iGPU) |
|---|---|---|
| `maxPreferredMeshWorkGroupInvocations` | 32 | 256 |
| `prefersLocalInvocationVertexOutput` | false | true |
| `prefersCompactPrimitiveOutput` | true | (not read) |

**Check the packer's values.** `meshopt_buildMeshlets` takes `max_vertices` and `max_triangles` as arguments; it has
no default. The "defaults" are the values that the packer (or the sample it came from) passes. Record them in the
content database next to each mesh.

**Rebuild the meshlets at runtime? Recommended: no. Make the size a cook parameter instead.**

- **It is possible.** The meshlet data holds every triangle (the meshlet vertex indices plus the local triangle
  indices give back the index buffer), so a rebuild needs no second copy of the source.
- **But a rebuild is not only `buildMeshlets`.** For "Raw" assets we will want cluster LOD (meshoptimizer's cluster
  LOD work, simplification over groups of meshlets). That hierarchy is built from the meshlets, so a new meshlet size
  rebuilds the whole hierarchy, simplification included. That is the expensive part, and it is not a load-time cost.
- **WASM has no mesh shaders.** WebGPU has no mesh shading stage, so the browser build needs another path (compute
  culling of meshlets, then indirect draws). Its meshlet size is not set by mesh shader limits, so the WASM concern
  does not apply to this choice.
- **This is the authoring/runtime split.** The archive and the "Raw" bake are the source. The runtime format is
  derived data: a content compiler recipe whose key includes the meshlet parameters (`cc::RecipeKey`). A second size
  is a second cook into a cache, made at install or on the first run, not a duplicate in the archive and not work at
  load time.
- **Measure before we add a second size.** Choose one canonical size inside the guaranteed limits, measure it on the
  4080, and add a per-vendor size only if a measurement shows a real gain.

### Open questions

- **8b-1.** Two sources list different preference orders for one texture class. Does the first source win, or do we
  take the best format that both accept? Decide when we have the real format list.
- **8b-2.** The canonical meshlet size: 64 vertices with 124 or 126 triangles, measured on the 4080?
- **8b-3.** The family bit question in thread 1.

## 8c. Loom render paths as device needs (open threads, 2026-11-12)

The goal (the author's): use cutting-edge features (`VK_KHR_copy_memory_indirect`, conditional rendering, device
generated commands) with fallback paths that degrade with device support, not code to the minimum common set. Loom
chooses how it writes and dispatches commands, so Loom is the third source of device needs, after the shader bundles
and the content.

The author calls this a **technique axis**, like a Lodestone variant axis. Base techniques do the common work of the
engine, and the higher-level drawing language calls them. How techniques, passes and the drawing language tie
together is Loom design: the author's and the render graph agent's (`docs/rendergraph-agent.md`), not this
handbook's. This section lists only what bootstrap and the planner must keep general.

### Threads

1. **Same pattern as the variant filter.** Before the device: declare each technique's paths in preference order.
   The planner enables what it can. After the device: Resolve chooses the best path from the **enabled set**, never
   from the physical device. A technique whose last path needs nothing is a Wanted need, never Required. Loom's path
   choice and the shader variant choice read the same enabled set, so they cannot disagree (for example, a device
   generated commands path with the variants that do not use it).
2. **Declare the paths statically.** The device is created once, but graphs can be built later (a new scene, a hot
   reload). If needs came from a built graph, a later graph could not add needs. Recommended: Loom declares the paths
   per technique (or per pass or command kind) as data, like a module's `Needs.Bundles`. A built graph only chooses
   among the enabled paths. Then the graph does not have to run before device creation. Freeze and Order need no
   device, so pruning the needs to the graphs that the app builds at boot stays possible later, if enabling an unused
   feature ever costs something.
3. **An alternative can be a group.** One path often needs several things together: an extension, a feature, and
   buffer device address (the indirect copy commands take device addresses). Today a capability's alternative is one
   item. The planner needs all-or-nothing groups. This is a small step: the planner already checks everything before
   it changes anything, so a group is checked whole, then enabled whole. Buffer device address is the author's design
   topic; flag it, do not design around it.
4. **Every Wanted need can be declined.** Today `Declined` takes capabilities only. It must take every kind of Wanted
   need (extension, feature, capability, format, Loom path), so that each fallback path runs and is tested on the RTX
   4080. Later: a test mode that boots once per tier. Untested fallbacks are what made runtime branching on device
   support too fragile before.
5. **Recovery chooses again.** Stopping and starting `GpuStage` (device loss, a GPU switch) can give a different
   enabled set. Loom must Resolve again, not keep the old choices.

### What this changes for step 4

Nothing in the step 4 code. It sets three rules for `bootstrap_vulkan` and the planner:

- Needs have alternatives, and an alternative can be a group.
- `Declined` applies to every kind of Wanted need.
- Every runtime choice (variant, transcode target, Loom path) reads the enabled set.

### Open questions

- **8c-1.** Where Loom declares its paths: per technique, per pass kind, or per command kind? (Loom design: the author
  and the render graph agent.)
- **8c-2.** Prune the needs to the graphs built at boot, or enable every declared path? Recommended: enable every
  declared path, until a measurement shows a cost.

## 9. bootstrap_vulkan: WindowStage, DeviceStage, GpuStage

```cpp
namespace bootstrap
{
    class WindowStage
    {
    public:
        [[nodiscard]] BootResult Start(const ContentStage& content, const PlatformWindowCreateInfo& create_info);
        void Stop();

        [[nodiscard]] PlatformWindowSystem& Platform() noexcept;
        /** @brief The surface and swapchain extensions, from glfwGetRequiredInstanceExtensions and the HDR config. */
        [[nodiscard]] std::span<const Need> Needs() const noexcept;
    };

    // ReadDeviceConfig fills every field from the config section and the arguments
    struct DeviceConfig
    {
        rhi::ApiVersion MinimumVersion{ rhi::ApiVersion::Vulkan13 };
        rhi::ValidationLayers Validation{ rhi::ValidationLayers::None };
        // Wanted capabilities to leave off, so that the fallback variants run on a device that has them
        std::vector<std::string> Declined;
    };

    /** The device filter that Loom's Resolve takes. It answers from the enabled set, not from the physical device. */
    struct DeviceFilter
    {
        lodestone::manifest::CapabilitySupportFn Supports{ nullptr };
        void* User{ nullptr };
        lodestone::manifest::DeviceLimits Limits;
    };

    class DeviceStage
    {
    public:
        /** @brief Creates the instance, then the surface (when a window exists), then chooses a physical device
         *  that meets every Required need, then creates the device with only the chosen enables. */
        [[nodiscard]] BootResult Start(const ContentStage& content,
                                       const DeviceRequirements& requirements,
                                       const DeviceConfig& config,
                                       WindowStage& window);
        /** @brief The headless path: no surface, and no present check. */
        [[nodiscard]] BootResult StartHeadless(const ContentStage& content,
                                               const DeviceRequirements& requirements,
                                               const DeviceConfig& config);
        void Stop();

        [[nodiscard]] rhi::RhiSystem& Rhi() noexcept;
        [[nodiscard]] DeviceFilter Filter() const noexcept;
    };

    class GpuStage
    {
    public:
        /** @brief Creates ResourceContext and, with a window, the swapchain. Then starts every selected module that
         *  has StartGpu. */
        [[nodiscard]] BootResult Start(DeviceStage& device, WindowStage& window);
        [[nodiscard]] BootResult StartHeadless(DeviceStage& device);
        void Stop();

        [[nodiscard]] rhi::ResourceContext& Resources() noexcept;
    };
}
```

**The order that presentation needs.** Physical device selection needs present support, which needs a surface. The
surface needs the instance and the window. So the chain is: window, then instance, then surface, then physical
device, then device, then swapchain. Today OceanFft creates the device first and the window second. The new order
requires two changes in PlatformSystem:

- `RequiredInstanceExtensions()`, from `glfwGetRequiredInstanceExtensions`, which needs `glfwInit` only;
- surface creation split from `CreateDefaultSwapchain`, so the surface exists before the device.

`DeviceConfig::Declined` is the brief's switch "that forces the off path" (section 7 there). With it you can test
the fallback variants on your 4080.

Questions:

- **9a.** The sketch has `Start(..., WindowStage&)` and a separate `StartHeadless(...)`. The alternative is one
  `Start` that takes a `WindowStage*`, where null means headless. Recommended: the separate names, because a null
  pointer hides the headless path in a call that looks the same as the windowed one. `ComputeManifestTest` and
  `GpuPyramidTest` are the headless callers.
- **9b.** PlatformSystem is not my module. The two changes above are small port work. May I make them, or do you
  want to?

## 10. What it looks like from `main`

### The cooker console (links `bootstrap` only)

```cpp
int main(int argc, char* argv[])
{
    bootstrap::LaunchStage launch;
    const bootstrap::BootResult launched = launch.Start(std::span{ argv, static_cast<size_t>(argc) },
                                                        k_CookerModules,
                                                        bootstrap::Stage::Core);

    if (!launched.Succeeded())
    {
        std::println(stderr, "{}", bootstrap::FormatFailure(launched));
        return 1;
    }

    bootstrap::CoreStage core;
    const bootstrap::BootResult started = core.Start(launch);

    if (!started.Succeeded())
    {
        std::println(stderr, "{}", bootstrap::FormatFailure(started));
        return 1;
    }

    cc::Executor executor(core.Scheduler(), k_KindRegistry, recipes);
    return RunCook(core, executor);
}
```

The content compiler is not a module in the cooker, because it is what the cooker is. In an editor profile it can be
a module (`content_compiler` in section 6).

### OceanFft

```cpp
int main(int argc, char* argv[])
{
    bootstrap::LaunchStage launch;
    ReturnOnFailure(launch.Start(Arguments(argc, argv), k_OceanModules, bootstrap::Stage::Gpu));

    bootstrap::CoreStage core;
    ReturnOnFailure(core.Start(launch));

    bootstrap::ContentStage content;
    ReturnOnFailure(content.Start(core, k_OceanBundles));

    bootstrap::WindowStage window;
    ReturnOnFailure(window.Start(content, ReadWindowCreateInfo(launch)));

    const bootstrap::DeviceRequirements requirements = bootstrap::GatherDeviceRequirements(content, window.Needs());

    bootstrap::DeviceStage device;
    ReturnOnFailure(device.Start(content, requirements, ReadDeviceConfig(launch), window));

    bootstrap::GpuStage gpu;
    ReturnOnFailure(gpu.Start(device, window));

    OceanScene scene(gpu, ReadOceanSettings(launch));
    return RunFrameLoop(window, scene);
}
```

`ReturnOnFailure` stands for the four-line `if` block that the cooker shows. It is not a macro proposal.

- OceanFft's hard-coded extension lists go away. `VK_EXT_shader_object` comes from the bundles or from the
  `ShaderLibrary` spine need. The surface extensions come from `WindowStage`.
- `OceanScene` takes `GpuStage&` (or the parts it uses) instead of `RhiSystem*` and `PlatformWindowSystem*`.
- This draft does not include the frame loop, and modules get no per-frame hook. Today `OceanScene` calls ImGui and
  the tool server itself. A tick list is UE's tick groups, which is the next order problem. Wait for a real need.

## 11. Changes inside RhiSystem (mine)

1. `RhiSystem` becomes default-constructible, with `[[nodiscard]] RhiSystemResult StartInstance(...)` and
   `StartDevice(...)`. Two steps, because the surface comes between them. No `throw`.
2. Delete `RhiSystem(const char* cfg_file_path)`. No live code calls it.
3. The device create info gains Required, Wanted and Declined capability names, and a surface for the present check.
4. The enabled feature chain: zeroed structs with only the chosen members set. The supported chain stays for
   queries. `GenerateExtensionAndFeatureHeaders.py` writes the (struct, member) to (`sType`, offset) table.
5. The enabled set, with a `Supports` function over it, and `DeviceLimits` read from the device properties.
6. Move `k_SetObjectNameFn` and `k_DebugLogicalDeviceHandle` into `Device`. They are the hidden singleton.
7. Move `ShaderBundle` to `shader_bundle`. Remove the `profile_name = "spirv"` default argument from
   `ShaderLibrary::Open`.

## 12. Suggested order of work

1. RhiSystem items 2, 6 and 7. These are small and independent, and they unblock the rest. Done 2026-11-11, except
   item 6, which moves to step 4 with `DeviceStage` (the author's call).
2. `bootstrap`: `BootResult`, `LaunchStage`, `CoreStage`, the descriptor checks, and `bootstrap_tests` (module list
   validation and profile selection, with no GPU). Then a cooker stub executable that proves the link has no RHI. A
   CMake check can assert that `rhi_system` is not in its link. Done 2026-11-11; `docs/rhi-agent.md` section 4b lists
   what differs from this draft.
3. `ContentStage` and `GatherDeviceRequirements`, with tests against cooked test bundles. Done 2026-11-11;
   `docs/rhi-agent.md` section 4c lists what differs from this draft.
4. RhiSystem items 1, 3, 4 and 5, then `bootstrap_vulkan`. The RhiSystem items are done (2026-11-11,
   `docs/rhi-agent.md` section 4e). `bootstrap_vulkan` done 2026-11-12 (section 4f there); item 6 moved to step 5.
5. Move OceanFft and the integration tests to the stages.

Steps 1 to 3 do not touch the device path. OceanFft keeps working until step 5.

## 12a. Boot timings (the author, 2026-11-11)

She asked for a high-level view of how long each stage and each module takes to start, so that time-to-run does not
creep up. The timings compile out of Release.

- **Switch:** `BOOTSTRAP_TIMINGS_ENABLED=$<IF:$<CONFIG:Release,MinSizeRel>,0,1>`, PUBLIC on `bootstrap`, the same
  pattern as `RHI_GPU_TIMERS_ENABLED`. In a build without it, the recorder is an empty type, and every call compiles
  to nothing.
- **What is recorded:** one `steady_clock` span per stage `Start`, one per module start function, and one per opened
  bundle inside `ContentStage`. `DeviceStage` also records its inner steps (instance, surface, physical device choice,
  device), because instance and device creation with validation are the likely large costs. That is about 20 spans
  for OceanFft, in a fixed array. No allocation.
- **Recorded always, printed on request.** In a build with timings, recording is always on. Two clock reads per span
  cost nothing next to a device creation. `--boot-timings` prints the table after the last stage, and an app can also
  read the spans (the tool server can expose them to agents later).
- **Validation skews the numbers.** The validation layer adds a large cost to instance and device creation. The
  table prints the validation level in its header, so that two runs are compared like for like.

```
boot timings (Debug, validation Full)
  stage     step                         ms
  Launch                               0.4
  Core                                 1.1
    module  agent_tools                0.3
  Content                             12.8
    bundle  OceanFft.ldmanifest       10.2
    bundle  ColorPipe.ldmanifest       2.5
  Window                              48.0
  Device                             310.5
    step    instance                 140.2
    step    physical device            3.1
    step    device                   167.0
  Gpu                                 95.3
    module  imgui                     22.4
  total                              468.1
```

The numbers above are invented to show the layout. They are not measurements.

## 13. All questions

| ID | Question | Recommended |
|---|---|---|
| 3a | Stages built in place with `Start` and `Stop`, or factories? | In place |
| 5a | Descriptors in their own modules, or in an adapter folder? | In the module |
| 5b | An unselected dependency: an error, or add it without a word? | Error |
| 5c | `GpuStartContext` defined by the linked backend, or descriptors as templates? | Defined by the backend |
| 6a | Each stage parses its own config section, or one parse up front? | Each stage |
| 6b | A flag registry for one `--help`? | Not now |
| 8a | Keep four views of provenance per need? | Keep |
| 8b-1 | Two sources order one texture class's formats differently: first source wins, or best common format? | Decide with the real format list |
| 8b-2 | The canonical meshlet size? | 64 vertices, 124 or 126 triangles, measured on the 4080 |
| 8b-3 | Does a supported format need its family feature bit enabled? | Read the spec first |
| 8c-1 | Where Loom declares its paths: per technique, pass kind or command kind? | Loom design (author and render graph agent) |
| 8c-2 | Prune needs to the graphs built at boot, or enable every declared path? | Enable every declared path until measured |
| 9a | Headless: `StartHeadless`, or a null window pointer? | `StartHeadless` |
| 9b | PlatformSystem changes: may I make them? | Your call |
| 2 | `ShaderBundle` moves to `shader_bundle`, and the cooker links the Lodestone client. Acceptable? | Yes |
