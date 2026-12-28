# EditorUi (`dd::ui`)

`EditorUi` holds the editor's immediate-mode layout, controls, theme and reflection Inspector, over Dear ImGui
(`imgui_module`). It takes no `RenderGraph`, Vulkan or WebGPU header.

## Components

- **`UiTheme`:** the item 15 tokens (`MakeEditorTheme`), spacing, the text roles (`TextRole`, `RoleSize`,
  `ResolveFont`) and `ApplyImGuiTheme`, the only code that writes `ImGuiStyle`. `ApplyImGuiTheme` also sets the one
  editor input behavior, `io.ConfigDragClickToInputText`.
- **`UiFrame`:** `dd::ui::Frame` (theme, fonts, data colors, proposal sink, DPI scale, time). The application opens
  one `FrameScope` per ImGui frame; widgets read `CurrentFrame()`, `CurrentTheme()`, `Px()` and `DataColor(name)`, so
  they take no theme, font or color parameter. The frame pointer is UI-thread only. With no scope open, a fallback
  frame has the editor theme, no fonts and DPI 1.
- **`DataColorRegistry`:** data colors (wind, swell, profiler queues) by name. The application fills it; a missing
  name returns magenta (`k_MissingColor`) so that it shows.
- **`UiLayout`:** headless rect solvers, and RAII scopes (`VBox`, `HBox`, `Grid`, `Card`, `PropertyRow`) on a
  `foundation::SmallVector` scope stack.
- **`UiControls`:** headers, folds, key-value readouts, toggles, segmented selectors, the old artist and angle
  sliders, and `DrawLitDrag`.
- **`OutputLog`:** a ring of log entries with a level filter, copy and clear. One thread writes and draws it (an
  assert checks); there is no lock.
- **`CommandLine`:** a text line with history on the up and down arrows. It returns the line on Enter; the
  application runs it (OceanFft runs `agent::RunToolLine`).
- **`EditProposal`:** deferred edits (`EditProposal`, `ProposalBuffer`, `ApplyEditProposal`), so the Inspector never
  writes the edited object.
- **`Inspector` and `WidgetRegistry`:** a read-only walker over `foundation::reflect::TypeInfo` and
  `FieldUiMetadata`, with drawers by widget tag or type name, and `FieldDecorator` for derived values.
- **`Remap` and `RemapRegistry`:** the seam between an artist's control and the fields of the reflection schema.

## Inspector rows

Every scalar kind draws in one row layout, `PropertyRow`:

- The label column is a fraction of the row (`LabelColumnFraction`, 0.38), clamped to `LabelColumnMin` and
  `LabelColumnMax` (96 and 190 px at DPI 1). A long label gets an ellipsis and a tooltip; the field's `Doc` is the
  tooltip too.
- A click on the label does nothing to the value. A right click on the label or the value opens the row menu:
  reset to default, copy value, copy field path.
- A dot in the left gutter marks a value that is not its default. The default is a value-initialized root object
  (`Inspector::Draw<T>` makes one); inside sequences, optionals and variants there is no default, so no mark and no
  reset.
- `FieldUiMetadata::Badge` draws a small tag at the right end of the label column, for example `WEATHER` on a field
  that another system will own. `Locked` makes the row read-only; it is off for every field today.

Numbers use `DrawLitDrag`: a relative drag (Alt is slower, Shift is faster), and a click and release without a move
types a value. It edits a double, with `ImGuiSliderFlags_NoRoundToFormat`, so Float64 fields keep their precision
and a drag is not rounded to the shown digits. The field is lit: a fill in the row's tint (`FieldUiMetadata::Tint`, a
data color name; empty means neutral white), a 2 px thumb at the value, and a cyan ring while it is hovered or held.
The unit is in the hint color after the value. A decorator's `SecondaryText` shows right-aligned in the field; a
`HintText` shows under the row, in the warning color when `HintIsWarning` is set.

Groups: `FieldUiMetadata::Group` puts fields under a small-caps heading with a hairline and an arrow, with no indent.
Groups draw in the order of their first field. A group with a `Folded` field starts closed and draws after the open
groups. Only groups fold; a nested struct gets a heading that does not fold, so a fold is at most one level deep.
`NotInInspector` hides a field from the Inspector only (`Hidden` hides it from the tools too).

## Remaps

A remap is a C++ class with a name, a control (label, range, unit, format, tint), `Read(object)` and
`Write(value, object, writes)`. One control can set many fields. `WidgetRegistry::Remaps()` holds the remaps by the
reflected type name and the field they follow; the Inspector draws each remap's row after that field, in its group,
with a `REMAP` badge, and turns an edit into `SetScalar` proposals through `ProposeRemap`. A remap after a field
that the Inspector skips does not draw. The decorator gets the remap's name as its path.

OceanFft's remaps (`applications/OceanFft/SeaStateEditor.cpp`): Wave order sets Spread, Regularity and SwellOrder
on lines through their defaults (0.5 is the default sea); Swell length sets SwellPeriod from the deep-water
wavelength, L = g T^2 / 2 pi.
