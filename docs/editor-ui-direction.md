# Editor UI direction (visual development)

Written 2026-11-25 by Opus, from a session with the author. This is the visual direction for the editor UI as a whole
(her words: "mostly"). It is the look, not the API. The first subject was the OceanFft panel (`OceanUi.cpp`), and the
evidence is in `docs/ui-eval/` (assessment, captures, references, capture tools).

## 1. Goal

Her words: "clean and minimal", "aerospace fonts, succinct, but still beautiful". The reference is the Endless Space 2
UI (`docs/ui-eval/references/es2_*.jpg`). She wanted this direction before, and the first attempt became too complex
and too heavy.

## 2. Principles

1. **Type makes the hierarchy, not boxes.** Size, weight, letter spacing and brightness separate title, label and
   value. A box is the last tool, not the first.
2. **Glass on purpose, or solid on purpose.** Never "almost opaque". A panel over a live scene is a scrim (a dark
   gradient, with a blur of the scene if possible) with text on it, judged on the composited output. A solid
   surface uses alpha 255.
3. **One accent color, one warning color.** Everything else is white and gray at a few brightness levels. The accent
   marks state only: active, selected, on.
4. **Color belongs to data.** Wind, swell, resources, timings by queue: a data color has a meaning and keeps it
   everywhere. A widget never takes a "tone" for decoration.
5. **Thin lines and circles.** Hairlines, rings, arcs, donuts. No chamfer motif, no corner reticles.
6. **One thing per view.** Empty space is part of the design. Split controls by audience (artist, look, engineer)
   before you add a tab.
7. **A hero readout where one exists.** The result of the inputs (for the ocean: Hs, Beaufort, the wind and swell
   compass) is shown large and light, like the ES2 planet readout.
8. **Decoration must be visible or absent.** An element below about 10 % contrast is deleted, not tuned.

## 3. Components

| Component | Look |
|---|---|
| Title | Light weight, capitals, wide letter spacing, an optional small icon. |
| Tabs | Text in capitals, no box. Active: accent color and a thin underline. One row. |
| Form row | Label left (dim), value right (bright, regular weight), unit small and dimmer. Generous row height. |
| Slider | A 1 to 2 px track, the filled part in the accent, a small circle or diamond handle. Ctrl-click to type, keyboard and slow drag work (build on `ImGui::SliderBehavior`). |
| Selector and toggle | Text options in a row; the selected one in the accent, with an underline or a quiet dark field. A toggle is a two-option selector. |
| Key-value block | A heading, then rows of label and right-aligned value with a small unit (ES2 "Global" block). |
| Section | A small capitals heading and a hairline. No card. |
| Readout | Large light numerals, rings and arcs for direction and proportion. |
| Table | Thin row separators, right-aligned numbers, a proportional bar in a data color where it helps. |
| Option row | One widget for presets, sky, tonemapper, models, multi-select bands, toggles and tabs. Text options in a row or grid. |
| Field row | Label left, one stock widget (combo, input) in the value column. The stock widget takes its look from `ImGuiStyle`. |
| Note | A dim italic line for help text. |

Built blocks (Iteration 1, `OceanUi.hpp`): `DrawSelector`, `DrawSelectorRow`, `DrawToggle`, `DrawSlider`,
`DrawAngleSlider`, `DrawSectionLabel`, `DrawKeyValue`, `BeginFieldRow`, `DrawNote`. See
`docs/ui-eval/ocean-ui-assessment.md` 7.3.

## 4. Tokens (to be set with her; the structure is fixed, the values are not)

- Surfaces: a scrim gradient, plus at most three solid levels with steps that show on the final image.
- Text: three levels (value, label, hint).
- Lines: one color at two strengths.
- Accent: one (ES2 uses a cyan). Warning: one (red or amber, not both).
- Data colors: a named set, each with one meaning.
- Type scale: three or four sizes. Spacing scale: 4, 8, 12, 16. Both multiplied by the DPI scale.
- `ImGuiStyle` is driven from the same tokens, so stock widgets match.

## 5. Rules learned from the first attempt

- Check every color on the composited output (ColorPipe composites the UI in nits over the scene). A capture is the
  test, not the constant in the code (`docs/ui-eval/ocean-ui-assessment.md` 1.2: alpha 252 let the ocean through).
- Colors per role, never per widget. One widget per pattern (the first attempt wrote the selectable-box row eight
  times).
- Keep ImGui's input model: no `InvisibleButton` sliders.
- House rules hold: no default arguments, no fake strings split around a parenthesis.
- A surface in front of a live scene is solid (alpha 255) until a blur of the scene exists. A dark surface at alpha
  240 showed a gray panel in the first capture of Iteration 1.
- A selected state is text color and an underline, not a box.
- A widget takes no color parameter. It takes the colors of its role.
- Surface steps are white overlays at a low alpha, so they show on any scene.
- Warning color means a problem or a held state (paused). It is never a tone for decoration.
- Do not pass fonts or the typeface mode to every call. Keep them in the frame context.
- A custom slider keeps ctrl-click, keyboard stepping and focus: build it on `SliderBehavior`.

## 6. Open

- Overlay on a live scene, or full-screen editor views (ES2 screens are full-screen)? This sets how far the scrim
  goes.
- Where the kit lives: shared (`ImGuiModule` or a small UI module) so that the editor, OceanFft and the graphics
  settings menu (`docs/scalability-plan.md`) use one kit. Her decision.
- The typeface: Blinker or Michroma for headings, and the body face. To try on captures.
- Next step offered: a prototype of the Ocean Sea State tab in this direction, A/B against `docs/ui-eval/views/` with
  the same script.
