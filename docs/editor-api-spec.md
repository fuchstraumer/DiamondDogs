# Editor API spec (working draft)

Started 2026-11-24. Status (2026-12-15): rounds 1 to 3 locked; E2 settled 2026-12-15. Phases 1a, 1b and 2 are done and committed. Phase 3a is committed and not yet in CMake. `docs/editor-agent.md` has the live state and plan.

This file is the running record for the DiamondDogs editor shell, layout layer, descriptor-driven UI, and JSON persistence. Each decision goes into "Decisions" with its date when the author answers it.

## Goals (from the author, 2026-11-24)

- Put a light editor shell over `OceanFft` (after its Loom port) so sea state presets, camera pose, and graphics settings save and reload cleanly, then reuse that shell for `NoiseGraph` and `PlanetLab`.
- Replace duplicated manual cursor math (as in `OceanUi.cpp`) with an intuitive `VBox`/`HBox` layout system over Dear ImGui, without a retained Slate/UMG widget tree.
- Drive standard UIs from `foundation::reflect::Describe<T>`: tag a struct or field, resolve the widget drawer, and walk the struct through `TypeInfo`.
- Give a lighter UE5 Play-In-Editor (PIE) feel while keeping standalone and editor code paths as close to identical as possible.
- Align edits with the planned single-committer store ("The Truth") and event-driven reactors so human edits, `AgentTools`, undo, and crash replay share one path.
- Keep WebGPU as a future editor target without blocking desktop progress.

## Facts gathered (2026-11-24)

### Reflection (`foundation/include/reflect`)

- `Describe<T>`, `Field`, `EnumCase`, `FieldMetadata`, `TypeInfo`, `ResolvePath`, and `SetValue` exist and have zero static initializers and zero allocations.
- `foundation::content::Encode` ignores `FieldMetadata`, type `Doc`, and enum case `Doc`. Adding UI metadata to `Describe<T>` never invalidates `ContentCompiler` recipe keys.
- `reflect/README.md` and `SeaState.reflect.hpp` already note that hard `Range` limits (for validation) differ from soft UI slider bounds.
- `TypeInfo` reads sequences, optionals, and variants, but has no mutation pointers for them (`vector` resize, `optional` emplace/reset, `variant` active alternative change).

### Content encoding and ContentCompiler (`foundation/include/content`, `modules/ContentCompiler`)

- `Encode` and `EncodeErased` write any described value to `JsonSink`, `BytesSink`, `HashSink`, or `TextSink`.
- No symmetric decoder exists yet. `nlohmann::json` is already vendored in `third_party/json` and used privately in `modules/AgentTools/src/ToolRpc.cpp`.
- `ContentCompiler` (`cc`) interns content-addressed recipe DAGs using `Kind::Version` to invalidate cached artifacts. It does not parse disk JSON or run schema migrations.

### ImGui and Loom (`modules/ImGuiModule`, `modules/RenderGraph`, `modules/ColorPipe`, `modules/InputSystem`)

- `third_party/imgui` is Dear ImGui `1.92.4 WIP` on the `master` branch (docking commented out), pinned at `d4f722d`. On 2026-12-15 she decided to update it to `v1.93.1` (or `v1.93.1-docking` with Phase 0).
- `ImGuiModule` sets `io.IniFilename = nullptr` and uses `IMGUI_IMPL_VULKAN_MINIMUM_IMAGE_SAMPLER_POOL_SIZE` for its descriptor pool.
- Loom already has both `vulkan` and `webgpu` backends, `OffscreenFrameTarget`, and `TargetSettleSeconds` resize debouncing.
- `ColorPipe` targets HDR (`ScRgbLinear`, `Hdr10Pq`) and avoids `_SRGB` swapchains. Stock `imgui_impl_vulkan` does not encode UI colors for HDR transfer functions.
- `InputSystem::InputFrame` already abstracts events, Unicode text, cursor coordinates, focus, and `CaptureFlags`.

### OceanFft (`applications/OceanFft`)

- `OceanUi.cpp` was 2,105 lines (1,544 on 2026-12-15, after the Loom port; the panel itself is now `OceanPanel` in `OceanLoomUi.cpp`, 647 lines) and repeats manual `GetCursorScreenPos`, column widths, and `ImDrawList` geometry across controls.
- `OceanScene::drawPanel()` hand-wires every `SeaState` slider even though `SeaState.reflect.hpp` already describes those fields.
- `SeaState` already follows "The One Simple Trick": artists author `SeaState`, and `ApplySeaState` transforms it into runtime `SpectrumParameters` and `SeaStateReadout`.

## Decisions (2026-11-24)

Locked across rounds 1 to 3:

- **E1 Single-window docking.** Switch `third_party/imgui` to the official `docking` branch and enable `ImGuiConfigFlags_DockingEnable` only. Do not enable OS multi-viewports (`ViewportsEnable`). This keeps the backend small and keeps WebGPU parity open.
- **E2 ImGui renderer backend: a Loom backend of our own** (settled 2026-12-15; was a deferral). Replace `imgui_impl_vulkan` with a renderer backend that records ImGui draw data as a Loom pass, with Slang shaders through Lodestone. Keep `imgui_impl_glfw`. Her reasons: no tonemapping or color conversion of the UI as a special case, and UI work goes through Loom directly, not through Record callbacks. Texture handles stay behind the `ImGuiModule` facade (`ImTextureID` is the bindless index), so `EditorUi` and `EditorShell` code does not change.
- **E3 Build topology (Path A).** Split applications into one runtime library (for example `OceanRuntime`) plus two thin entrypoints (`OceanFft` standalone and `OceanFftEditor`). Standalone links zero editor code. Runtime passes, simulation, and shaders contain zero `#ifdef WITH_EDITOR` branches.
- **E4 Snapshot-based PIE.** Play serializes authored reflected state to an in-memory snapshot and runs the simulation live. Stop decodes the snapshot back and resets simulation history. An optional Keep Changes action skips restore.
- **E5 RAII layout scopes (Style A).** Build `VBox`, `HBox`, `Grid`, `Card`, and `PropertyRow` as RAII scopes over Dear ImGui, not lambda trees. Each slot call moves ImGui's cursor, sets item width, and returns a `Rect`, so standard `ImGui::*` widgets and custom `ImDrawList` controls mix in one row.
- **E6 Inline UI hints in `Describe<T>`.** Place pure `constexpr` `FieldUiMetadata` inside `FieldMetadata`, and an optional `UiWidget` tag on `Describe<T>`. Keep `foundation` free of ImGui types. This keeps one schema per type for future LLVM or small-model descriptor generation.
- **E7 Pure deferred command writes.** `Inspector` reads `const TypeInfo&` and `const void*` only. Edits emit `EditProposal` records into a caller-supplied sink. Before the central store ("The Truth" reactor) exists, `OceanFftEditor` drains proposals at frame start through a thin applier using `SetValue`. When the store lands, swap only the sink.
- **E8 Derived readouts through `FieldDecorator`.** Keep `Describe<T>` strictly authored-only. Custom struct drawers may pass a `FieldDecorator` callback to `DrawDefaultFields` to show cooked or derived runtime values beside authored sliders.
- **E9 JSON first, binary-ready seam.** Use JSON for all three persistence scopes (presets, graphics config, editor session). Hide the parser in `foundation` `.cpp` files behind a `CanonicalSource` / `Decode` seam so swapping `nlohmann::json` for `yyjson` or `simdjson`, or adding binary `BytesSource`, changes zero callers.
- **E10 Schema compatibility.** Wrap saved JSON in an envelope (`schema`, `version`, `data`). Decode into default-initialized structs so missing fields keep C++ defaults. Warn and ignore unknown fields. Register optional `v(N)` to `v(N+1)` JSON upgraders per schema name for breaking renames.

## Module boundaries

```mermaid
flowchart TD
    FReflect["foundation::reflect\nDescribe, TypeInfo, FieldUiMetadata, ValueAccess"]
    FContent["foundation::content\nEncode, JsonSink, DecodeJson, CanonicalSource"]
    ImGuiMod["modules/ImGuiModule\nDocking backend, Fonts, UiTextureHandle facade"]
    EditorUi["modules/EditorUi\nUiTheme, VBox/HBox/Grid, Controls,\nWidgetRegistry, Inspector, EditProposal"]
    EditorShell["modules/EditorShell\nDock host, Panels, Menus, Viewport,\nPresetStore, SessionStore, PIE snapshot"]
    Loom["modules/RenderGraph (Loom)"]
    Runtime["OceanRuntime\nAuthored structs, Domain pipes, Loom passes"]
    Standalone["OceanFft.exe\nSwapchainFrameTarget + raw InputFrame"]
    EditorExe["OceanFftEditor.exe\nEditorShell + OffscreenFrameTarget + Custom drawers"]

    FContent --> FReflect
    EditorUi --> FReflect
    EditorUi --> ImGuiMod
    EditorShell --> EditorUi
    EditorShell --> FContent
    EditorShell --> Loom
    Runtime --> FReflect
    Runtime --> Loom
    Standalone --> Runtime
    EditorExe --> Runtime
    EditorExe --> EditorShell
```

Rules enforced by this graph:

- `foundation` never depends on ImGui, Vulkan, or WebGPU.
- `Runtime` never depends on `EditorUi`, `EditorShell`, or `ImGuiModule`.
- `EditorUi` and `EditorShell` never include Vulkan or WebGPU headers and never call `ImGui_ImplVulkan_*` directly.
- All new editor modules are single-threaded on the UI/frame thread and use zero locks.

## API specification

All public signatures below follow DiamondDogs style: no default arguments (use explicit overloads or named constants), no `std::expected<void, E>` (use `[System]Result` types), signed `int32_t`/`int64_t` for counts and sizes, and light headers with forward declarations.

### Pillar 1: Reflection extensions and JSON persistence (`foundation`)

#### 1.1 `TypeInfo` container mutation hooks (`foundation/include/reflect/TypeInfo.hpp`)

```cpp
namespace foundation::reflect
{
    struct TypeInfo
    {
        // Existing members remain unchanged.
        std::string_view UiWidget;

        // Sequence mutation: non-null for std::vector, null for std::array and std::span.
        bool (*ResizeSequence)(void* sequence, int64_t new_count);

        // Optional mutation: non-null for std::optional.
        void* (*EmplaceOptional)(void* optional);
        void (*ResetOptional)(void* optional) noexcept;

        // Variant mutation: default-constructs alternative at index and returns its address.
        void* (*EmplaceVariant)(void* variant, int32_t index);
    };
}
```

#### 1.2 Pure-data UI metadata (`foundation/include/reflect/Describe.hpp`)

```cpp
namespace foundation::reflect
{
    enum class UiScale : uint8_t
    {
        Invalid = 0,
        Linear,
        Logarithmic,
    };

    struct FieldUiMetadata
    {
        std::string_view Label;
        std::string_view Group;
        std::string_view Widget;
        std::optional<FieldRange> Slider;
        double Step{ 0.0 };
        UiScale Scale{ UiScale::Linear };
        std::string_view Format;
    };

    struct FieldMetadata
    {
        std::string_view Unit;
        std::optional<FieldRange> Range;
        std::string_view Doc;
        bool ReadOnly{ false };
        bool Hidden{ false };
        bool Required{ false };
        FieldUiMetadata Ui{};
    };
}
```

Compile-time check addition in `CheckStructDescriptor<T>()`:

- Verify `FieldUiMetadata::Slider` has `Min <= Max` and no NaN limit (same helper as `RangeIsOrdered`).
- When both `Range` and `Ui.Slider` are set, check that `Ui.Slider` falls within `Range` so a slider cannot offer illegal values.

#### 1.3 JSON decode and schema envelope (`foundation/include/content/JsonDecode.hpp`)

```cpp
namespace foundation::reflect
{
    struct TypeInfo;
}

namespace foundation::content
{
    enum class DecodeIssueKind : uint8_t
    {
        Invalid = 0,
        MalformedJson,
        SchemaMismatch,
        UnsupportedVersion,
        UnknownField,
        TypeMismatch,
        OutOfRange,
        UnknownEnumCase,
        InvalidVariantType,
        SequenceLengthMismatch,
    };

    struct DecodeIssue
    {
        DecodeIssueKind Kind{ DecodeIssueKind::Invalid };
        std::string Path;
        std::string Message;
    };

    struct DecodeOptions
    {
        bool IgnoreUnknownFields{ true };
        bool ClampOutOfRange{ false };
    };

    inline constexpr DecodeOptions k_LenientDecodeOptions
    {
        .IgnoreUnknownFields = true,
        .ClampOutOfRange = true,
    };

    inline constexpr DecodeOptions k_StrictDecodeOptions
    {
        .IgnoreUnknownFields = false,
        .ClampOutOfRange = false,
    };

    struct DecodeResult
    {
        std::vector<DecodeIssue> Warnings;
        std::vector<DecodeIssue> Errors;

        [[nodiscard]] bool Succeeded() const noexcept;
    };

    struct DocumentHeader
    {
        std::string Schema;
        int32_t Version{ 0 };
    };

    // Migrates a JSON "data" document from one version to the next. Runs before typed decode.
    using JsonMigrationFn = bool (*)(std::string& json_data, std::string& error_message);

    struct SchemaMigration
    {
        std::string_view Schema;
        int32_t FromVersion{ 0 };
        int32_t ToVersion{ 0 };
        JsonMigrationFn Migrate{ nullptr };
    };

    [[nodiscard]] DecodeResult DecodeJsonErased(const reflect::TypeInfo& type,
                                                void* object,
                                                std::string_view json_text,
                                                const DecodeOptions& options);

    [[nodiscard]] DecodeResult DecodeDocumentErased(const reflect::TypeInfo& type,
                                                    int32_t expected_version,
                                                    void* object,
                                                    std::string_view json_text,
                                                    std::span<const SchemaMigration> migrations,
                                                    const DecodeOptions& options);

    [[nodiscard]] JsonResult<std::string> EncodeDocumentErased(const reflect::TypeInfo& type,
                                                               int32_t version,
                                                               const void* object,
                                                               JsonStyle style);
}
```

JSON parser choice:

- Start with vendored `nlohmann::json` hidden in `JsonDecode.cpp` for zero new third-party dependencies.
- Keep the decode boundary format-clean so swapping to `yyjson` (2 C files, ~1.8 GB/s) or `simdjson` (~2 to 4 GB/s) or adding a binary `BytesDecode` touches only `foundation` internals.

#### 1.4 Three persistence scopes for `OceanFft`

| Scope | Authored structs | Disk location | Decode policy |
|---|---|---|---|
| **Presets** | `ocean::SeaState`, `ocean::AtmosphereSettings` | `assets/presets/sea_states/<name>.json` | `IgnoreUnknownFields = true`, `ClampOutOfRange = false` |
| **Graphics config** | `OceanGraphicsSettings` (MSAA, anisotropy, TAA, tonemapper, exposure, bloom, async compute) | `<user_config>/DiamondDogs/ocean_graphics.json` | `k_LenientDecodeOptions` |
| **Editor session** | `OceanEditorSession` (`ArcballCamera::State`, active preset name, open panel IDs, active tab, paused, time scale) | `<user_config>/DiamondDogs/ocean_session.json` | `k_LenientDecodeOptions` |

### Pillar 2: `ImGuiModule` texture facade (`modules/ImGuiModule`)

Keep backend details out of `EditorUi` and `EditorShell`:

```cpp
struct UiTextureHandle
{
    uint64_t Value{ 0u };

    [[nodiscard]] bool IsValid() const noexcept;
};

struct ImGuiModuleCreateInfo
{
    // Existing fields plus:
    std::filesystem::path IniFilePath;
    int32_t MaxUserTextures{ 64 };
};

class ImGuiModule
{
public:
    // Existing methods plus:
    [[nodiscard]] UiTextureHandle RegisterTexture(const rhi::ImageHandle& image,
                                                  const rhi::SamplerHandle& sampler);
    void UnregisterTexture(UiTextureHandle handle);
};
```

When a custom Loom/Slang ImGui backend replaces `imgui_impl_vulkan`, only `ImGuiModule` changes.

### Pillar 3: RAII `VBox` / `HBox` layout and theme (`modules/EditorUi`)

#### 3.1 Layout primitives (`modules/EditorUi/include/UiLayout.hpp`)

```cpp
struct ImVec2;

namespace dd::ui
{
    struct Rect
    {
        float MinX{ 0.0f };
        float MinY{ 0.0f };
        float MaxX{ 0.0f };
        float MaxY{ 0.0f };

        [[nodiscard]] float Width() const noexcept;
        [[nodiscard]] float Height() const noexcept;
        [[nodiscard]] Rect Inset(float horizontal, float vertical) const noexcept;
    };

    enum class SizeKind : uint8_t
    {
        Invalid = 0,
        Fit,
        Fixed,
        Fraction,
        Fill,
    };

    struct SizeSpec
    {
        SizeKind Kind{ SizeKind::Fit };
        float Value{ 0.0f };

        [[nodiscard]] static constexpr SizeSpec Fit() noexcept;
        [[nodiscard]] static constexpr SizeSpec Fixed(float pixels) noexcept;
        [[nodiscard]] static constexpr SizeSpec Fraction(float ratio) noexcept;
        [[nodiscard]] static constexpr SizeSpec Fill(float weight) noexcept;
        [[nodiscard]] static constexpr SizeSpec FillEqual() noexcept;
    };

    enum class CrossAlign : uint8_t
    {
        Invalid = 0,
        Start,
        Center,
        End,
        Stretch,
    };

    struct BoxStyle
    {
        float Gap{ 6.0f };
        float PaddingX{ 0.0f };
        float PaddingY{ 0.0f };
        CrossAlign Align{ CrossAlign::Stretch };
        uint32_t BackgroundColor{ 0u };
        uint32_t BorderColor{ 0u };
        float Rounding{ 0.0f };
    };

    inline constexpr BoxStyle k_DefaultBoxStyle{};

    class VBox
    {
    public:
        explicit VBox(const BoxStyle& _style);
        VBox(const Rect& _bounds, const BoxStyle& _style);
        ~VBox();

        VBox(const VBox&) = delete;
        VBox& operator=(const VBox&) = delete;

        // Reserves vertical space, places ImGui cursor, sets item width, and returns the slot Rect.
        [[nodiscard]] Rect Slot(SizeSpec height);
        void Spacer(float pixels);
        void Divider();
    };

    class HBox
    {
    public:
        HBox(float _height, std::span<const SizeSpec> _columns, const BoxStyle& _style);
        HBox(const Rect& _bounds, std::span<const SizeSpec> _columns, const BoxStyle& _style);
        ~HBox();

        HBox(const HBox&) = delete;
        HBox& operator=(const HBox&) = delete;

        // Advances to the next pre-declared column, moves ImGui cursor, sets item width, and returns Rect.
        [[nodiscard]] Rect Next();
    };

    class Grid
    {
    public:
        Grid(int32_t _columns, float _rowHeight, float _gapX, float _gapY);
        ~Grid();

        Grid(const Grid&) = delete;
        Grid& operator=(const Grid&) = delete;

        [[nodiscard]] Rect NextCell();
    };

    class Card
    {
    public:
        Card(std::string_view _title, AccentTone _tone);
        ~Card();

        Card(const Card&) = delete;
        Card& operator=(const Card&) = delete;
    };
}
```

Implementation notes:

- Maintain a compact layout scope stack using `foundation::SmallVector` (`is_inline()` checked in Debug) so typical depths execute with zero heap allocation and lean copy/move codegen.
- `Slot()` and `Next()` both call `ImGui::SetCursorScreenPos` + `ImGui::PushItemWidth(rect.Width())` and return `Rect`, so raw `ImGui::*` widgets and custom `ImDrawList` telemetry controls share one layout path.
- Extract the color palette, font lookup, and hover smoothing from `OceanUi.cpp` into `dd::ui::UiTheme`.

### Pillar 4: Descriptor-driven `Inspector`, `WidgetRegistry`, and `EditProposal` (`modules/EditorUi`)

#### 4.1 Store-ready deferred edit proposals (`modules/EditorUi/include/EditProposal.hpp`)

```cpp
namespace dd::ui
{
    enum class CommitKind : uint8_t
    {
        Invalid = 0,
        Preview, // Live scrub while dragging (apply for preview, do not push undo step)
        Commit,  // User released control or confirmed text (commit undo step and replay event)
    };

    enum class ProposalOp : uint8_t
    {
        Invalid = 0,
        SetScalar,
        ResizeSequence,
        EmplaceOptional,
        ResetOptional,
        SetVariantIndex,
    };

    // Owned scalar value so proposals safely outlive the ImGui frame.
    using OwnedScalarValue = std::variant<bool, int64_t, uint64_t, double, std::string>;

    struct EditProposal
    {
        uint64_t TargetId{ 0u };
        std::string Path;
        ProposalOp Op{ ProposalOp::SetScalar };
        CommitKind Commit{ CommitKind::Preview };
        OwnedScalarValue Value{};
        int64_t IntArgument{ 0 }; // New sequence count or variant index
    };

    class EditProposalSink
    {
    public:
        virtual ~EditProposalSink() = default;
        virtual void Push(EditProposal proposal) = 0;
    };
}
```

How this connects to the future Store ("The Truth"):

- **Before the Store exists:** `OceanFftEditor` implements a 40-line `DirectProposalQueue` that collects proposals during `DrawFrame()` and applies them at the start of the next frame via `foundation::reflect::SetValue` (plus container ops), then triggers domain pipes (`ApplySeaState`).
- **When the Store lands:** Swap `DirectProposalQueue` for `Store::Propose`. `EditorUi`, `Inspector`, and custom drawers do not change.

#### 4.2 Derived readouts and custom drawer registry (`modules/EditorUi/include/Inspector.hpp`)

```cpp
namespace foundation::reflect
{
    struct FieldMetadata;
    struct TypeInfo;
}

namespace dd::ui
{
    struct FieldDecoration
    {
        std::string SecondaryText; // Example: "(10.2 m/s)" or "(gamma 3.3)"
        std::string HintText;      // Example: Beaufort description from SeaStateReadout
    };

    using FieldDecoratorFn = std::optional<FieldDecoration> (*)(std::string_view field_path,
                                                                const void* user_data);

    struct FieldDecorator
    {
        FieldDecoratorFn Callback{ nullptr };
        const void* UserData{ nullptr };
    };

    inline constexpr FieldDecorator k_NoDecorator{};

    class Inspector;
    struct UiTheme;

    struct DrawContext
    {
        Inspector& Owner;
        const UiTheme& Theme;
        const ImGuiFontSet& Fonts;
        EditProposalSink& Proposals;
        uint64_t TargetId{ 0u };
        std::string_view FieldPath;
        const foundation::reflect::FieldMetadata* Metadata{ nullptr };
        bool ReadOnly{ false };
        FieldDecorator Decorator{};

        // Walks all non-hidden struct fields using Describe<T> metadata and the provided decorator.
        void DrawDefaultFields(const foundation::reflect::TypeInfo& type,
                               const void* object,
                               FieldDecorator decorator) const;
    };

    using ErasedDrawerFn = void (*)(const DrawContext& context,
                                    const foundation::reflect::TypeInfo& type,
                                    const void* value);

    class WidgetRegistry
    {
    public:
        void RegisterTag(std::string_view tag, ErasedDrawerFn drawer);
        void RegisterTypeName(std::string_view type_name, ErasedDrawerFn drawer);
        void RegisterBuiltins();

        [[nodiscard]] ErasedDrawerFn Resolve(const foundation::reflect::TypeInfo& type,
                                             const foundation::reflect::FieldMetadata* metadata) const noexcept;
    };

    class Inspector
    {
    public:
        Inspector(const WidgetRegistry& _registry, const UiTheme& _theme, const ImGuiFontSet& _fonts);

        void DrawErased(uint64_t target_id,
                        std::string_view root_label,
                        const foundation::reflect::TypeInfo& type,
                        const void* object,
                        EditProposalSink& proposals,
                        FieldDecorator decorator) const;

        template<typename T>
        void Draw(uint64_t target_id,
                  std::string_view root_label,
                  const T& object,
                  EditProposalSink& proposals,
                  FieldDecorator decorator) const;
    };
}
```

Drawer resolution order inside `WidgetRegistry::Resolve`:

1. Field tag: `metadata->Ui.Widget` (for example `"AngleSlider"`, `"ColorRgb"`, `"Percent"`).
2. Type tag: `type.UiWidget` (for example `"ocean.SeaStatePanel"`).
3. Type name: `type.Name` (for example `"ocean.ExposureSettings"`).
4. Built-in fallback by `TypeKind`:
   - `Bool`: telemetry toggle switch.
   - `Int`, `Float32`, `Float64`: slider when `Ui.Slider` or bounded `Range` exists; drag control otherwise.
   - `Enum`: segmented selector for 4 or fewer cases; combo box otherwise.
   - `String`: input text box (or read-only label when `WriteString == nullptr` or `ReadOnly`).
   - `Struct`: groups adjacent fields by `Ui.Group` into collapsible sections and renders two-column `PropertyRow`s.
   - `Sequence`: compact inline row for fixed numeric arrays of length 2 to 4; expandable list with add/remove buttons for `std::vector`.
   - `Optional`: enable checkbox plus child fields when present.
   - `Variant`: alternative combo box plus active alternative fields.

### Pillar 5: Editor shell and runtime boundary (`modules/EditorShell`)

#### 5.1 Runtime contract (zero editor coupling)

An application runtime library (such as `OceanRuntime`) exposes only:

1. `RegisterPasses(loom::GraphBuilder& graph, loom::FrameTargetKey output_target)`
2. `Tick(const input::InputFrame& frame, double sim_delta_seconds)`
3. Const access to authored structs (`const SeaState&`, `const ExposureSettings&`, ...) and derived readouts (`const SeaStateReadout&`), plus an `ApplyAuthoredState(...)` entry point for frame-start proposal application and PIE snapshot restore.

#### 5.2 Editor shell interface (`modules/EditorShell/include/EditorShell.hpp`)

```cpp
namespace dd::editor
{
    enum class DockSlot : uint8_t
    {
        Center = 0,
        Left,
        Right,
        Bottom,
    };

    enum class PlayState : uint8_t
    {
        Editing = 0,
        Playing,
        Paused,
    };

    class EditorPanel
    {
    public:
        virtual ~EditorPanel() = default;

        [[nodiscard]] virtual std::string_view Id() const noexcept = 0;
        [[nodiscard]] virtual std::string_view Title() const noexcept = 0;
        [[nodiscard]] virtual DockSlot DefaultSlot() const noexcept = 0;
        virtual void Draw(ui::Inspector& inspector, ui::EditProposalSink& proposals) = 0;
    };

    class EditorShell
    {
    public:
        EditorShell(ImGuiModule& _imgui, const EditorShellConfig& _config);
        ~EditorShell();

        void RegisterPanel(std::unique_ptr<EditorPanel> panel);
        void SetViewportTexture(UiTextureHandle texture);

        // Builds the single-window dockspace, menu bar, status bar, viewport, and registered panels.
        void DrawFrame(ui::EditProposalSink& proposals);

        // Filters platform input so camera/runtime input runs only when the viewport owns focus.
        [[nodiscard]] input::CaptureFlags ComputeRuntimeCapture() const noexcept;
        [[nodiscard]] loom::Extent2D DesiredViewportExtent() const noexcept;
        [[nodiscard]] PlayState CurrentPlayState() const noexcept;
    };
}
```

## Phased roadmap (the `OceanFft -> Loom` port is done)

### Phase 0: Docking branch and `ImGuiModule` prep
- Switch `third_party/imgui` to the official `docking` branch (single-window docking enabled).
- Add `IniFilePath`, `MaxUserTextures`, and `UiTextureHandle` (`RegisterTexture` / `UnregisterTexture`) to `ImGuiModule`.
- Verify `ImGuiTest` builds and passes with zero validation messages on both `ninja-msvc` and `ninja-clang-cl`.

### Phase 1: Reflection mutation and JSON persistence (`foundation`)
- Add `UiWidget` and container/optional/variant mutation pointers to `TypeInfo`.
- Add `FieldUiMetadata` to `Describe.hpp` and compile-time slider-range checks to `CheckStructDescriptor`.
- Verify all existing `foundation_tests` and `known_answer_keys` tests pass unchanged.
- Implement `DecodeJsonErased`, `DecodeDocumentErased`, and `EncodeDocumentErased` in `foundation` (with unit tests for every `TypeKind`, partial defaults, unknown-field warnings, out-of-range handling, and schema migrations).
- Add `Describe<T>` headers for `ArcballCamera::State`, `OceanGraphicsSettings`, and `OceanEditorSession`.

### Phase 2: `EditorUi` layout and theme (`modules/EditorUi`)
- Create `modules/EditorUi` depending on `foundation` and `ImGuiModule`.
- Extract `UiTheme` and reusable telemetry controls (`ArtistSlider`, `AngleSlider`, `TelemetryToggle`, `PresetButton`, `SectionHeader`, `GpuTimingsView`) from `OceanUi.cpp`.
- Implement RAII `VBox`, `HBox`, `Grid`, `Card`, and `PropertyRow`.

### Phase 3: `Inspector`, `WidgetRegistry`, and deferred `EditProposal` (`modules/EditorUi`)
- Implement `WidgetRegistry` (built-in tags and `TypeKind` fallbacks), `Inspector`, `FieldDecorator`, and `EditProposal`.
- Annotate `SeaState.reflect.hpp`, `ExposureSettings`, `FoamSettings`, and `OceanGraphicsSettings` with `FieldUiMetadata`.
- Register the custom `"ocean.SeaStatePanel"` drawer (compass reticle + `FieldDecorator` for `SeaStateReadout` / `SpectrumParameters` + `DrawDefaultFields`).

### Phase 4: `EditorShell` and Path A split on `OceanFftLoom`
- Split `OceanFft` Loom code into `OceanRuntime` library + `OceanFft` standalone + `OceanFftEditor`.
- Wire `EditorShell` with `ViewportPanel` (bound to Loom's `OffscreenFrameTarget`), `PresetStore`, `SessionStore`, and snapshot-based PIE Play/Pause/Stop/Keep Changes.
- The Loom ImGui backend (E2) comes before this phase (`docs/editor-agent.md`, step 4). An `InputFrame` bridge to replace `imgui_impl_glfw` is still open.

## Open items (deferred until implementation)

- Decide on `nlohmann::json` vs. `yyjson` when Phase 1 starts (hidden behind `JsonDecode.cpp` either way).
- Decide on the Store's name and event-log schema when "The Truth" design starts; `EditProposal` is designed to feed directly into it.
- Evaluate LLVM/libclang or lightweight model-assisted generation for `.reflect.hpp` once 5+ authored types use `FieldUiMetadata`.
