# settings-overlay-surface Specification

## Purpose
Define the host-owned Settings overlay surface and the settings catalog behavior behind it. The
overlay must expose built-in and plugin settings through typed editors, searchable groups, accurate
helper copy, immediate persistence, and allocation-bounded rendering.

## Requirements

### Requirement: Host-Owned Settings Tab

MicroIDE SHALL expose a host-owned Settings view reachable from the menu bar (Help → Settings…), the rail's Settings item, and a keyboard accelerator. The view SHALL open as an editor tab in the focused editor group, or focus the existing Settings tab; it SHALL NOT render as a modal overlay, SHALL NOT spawn an OS dialog, and SHALL close like any tab.

#### Scenario: Overlay opens and consumes input focus
- **WHEN** the user invokes the Settings action
- **THEN** a Settings tab opens in the focused editor group with keyboard focus in its filter input, and the editor column's full height is available to it whether or not the bottom panel is open

#### Scenario: Overlay is host-owned
- **WHEN** the source tree is searched for settings rendering
- **THEN** the view's rendering SHALL be owned by `SettingsViewService` and SHALL NOT be replaceable by a plugin

### Requirement: Overlay Lists All Settings With Type-Aware Editors

The Settings view SHALL list every entry returned by `AllSettingInfos(plugin_host)` under its category (built-in categories, then plugins), with a category list showing each category's count of matching rows. The view SHALL NOT repeat its tab's name in a header of its own; its first row SHALL be the filter. A pick-one control at the filter row's right SHALL select the write scope (User or Project) for the whole view, its chosen segment marked with the accent bar; rows SHALL NOT carry a per-row scope button. A newly opened Settings view SHALL start on User, and a scope the user picks SHALL hold for as long as that tab stays open. Each entry SHALL render its name, a one-line description, and a type-aware editor: toggle for `Bool`, integer stepper for `Int`, numeric stepper for `Float`, a choice for `Enum`, and single-line text input for `String`. A stepper SHALL be a left and a right chevron glyph button around its value, and a choice SHALL be its value as a plain text action followed by a down chevron, as wide as its label; neither SHALL draw a border. Only the text input, which the user types into, SHALL keep a frame. A row whose effective value differs from its default SHALL show a neutral dot and a reset glyph, and SHALL NOT show the accent bar. A Modified only filter SHALL list just those rows.

#### Scenario: Built-in setting renders with the right editor
- **WHEN** a built-in setting of type `Bool` is rendered
- **THEN** the row SHALL render a toggle whose state reflects the current value, and changing the toggle SHALL persist immediately through `PersistenceService` in the selected scope

#### Scenario: A new Settings view writes to the user layer
- **WHEN** the Settings view opens after Project was chosen in a Settings tab that has since closed
- **THEN** its scope control SHALL show User chosen, and a change SHALL persist in the user layer until the user picks Project in this tab

#### Scenario: Enum setting shows declared values only
- **WHEN** a setting of type `Enum` is rendered
- **THEN** the choice SHALL offer exactly the declared `enum_values`, SHALL show the current value, and the view SHALL NOT accept arbitrary text input for that setting

#### Scenario: Steppers and choices are unboxed
- **WHEN** the Editor category shows Tab Size and Word Wrap
- **THEN** Tab Size SHALL read as a left chevron, its value and a right chevron with no border, Word Wrap SHALL read as its value and a down chevron with no border, and the chevron or choice under the pointer SHALL fill

#### Scenario: A choice opens its values
- **WHEN** the user clicks a choice, or presses Enter or Space on its selected row
- **THEN** a menu anchored to the choice SHALL list every declared value with the current one checked and highlighted, so Enter keeps it and the arrows move from it, the choice SHALL stay filled while the menu is open, and picking a value SHALL write it in the selected scope and close the menu; Escape SHALL close it and change nothing, and Left and Right on the selected row SHALL still step through the values without opening it

#### Scenario: Reset to default
- **WHEN** the user activates a modified row's reset glyph
- **THEN** the view SHALL restore the spec's default value in the selected scope, persist it, and remove the row's dot and reset glyph

#### Scenario: Modified only
- **WHEN** the user turns on Modified only
- **THEN** only rows whose effective value differs from the default are listed, and the category counts reflect that filter

### Requirement: Font Pickers List Fixed-Width Latin Families

The pickers of `editor.font_family` and `terminal.font_family` SHALL list only the installed families that are fixed width (fontconfig spacing mono or charcell) and draw every ASCII letter, built when a picker first opens and never at idle. The setting SHALL stay a free string: a typed or saved family outside the list SHALL still apply and show as the current value. `editor.font_family` sets the editor and the interface; its description SHALL say so and name the terminal's own setting.

#### Scenario: An emoji font that claims mono
- **WHEN** fontconfig reports `Noto Color Emoji` with spacing mono
- **THEN** the picker SHALL NOT list it, because it draws no ASCII letter

#### Scenario: A saved proportional family
- **WHEN** `editor.font_family` holds a proportional family from before
- **THEN** that family SHALL still apply and show as the current value

### Requirement: Overlay Provides Search And Filter

The overlay SHALL include a single-line search input that filters the visible settings by case-insensitive substring match on `id`, `label`, and `description`.

#### Scenario: Search narrows the list
- **WHEN** the user types into the search input
- **THEN** the rendered list SHALL include only settings whose id, label, or description contains the query as a case-insensitive substring, with empty groups omitted

#### Scenario: Search clears
- **WHEN** the search input is empty
- **THEN** every grouping SHALL render in its declared order

### Requirement: Built-in Settings Catalog Covers User-Facing Gaps

`BuiltinSettingSpecs()` SHALL include the following keys in addition to the existing `editor.tab_size`, `editor.indent_width`, `editor.soft_tabs`, `editor.wrap`, `editor.colorscheme`, and `ui.scale`: `editor.font_family` (string), `editor.font_size` (int, range 8..32), `editor.line_endings` (enum: `lf`/`crlf`/`auto`), `editor.save.trim_trailing_whitespace` (bool), `editor.save.ensure_final_newline` (bool), `editor.format_on_save` (bool), `editor.autosave` (enum: `off`/`on_focus_change`/`after_delay`), `editor.autosave.delay_ms` (int, range 200..60000; idle debounce before an `after_delay` autosave), `editor.hover_delay_ms` (int, range 0..2000), `ui.layout_mode` (enum: `auto`/`regular`/`compact`), `ui.layout_compact_breakpoint_px` (int, range 600..2000), `ui.scrollbar_size` (enum: `compact`/`regular`/`large`), `ui.resize_handle_size` (enum: `compact`/`regular`/`large`), `ui.show_status_bar` (bool), `terminal.shell` (string), `terminal.font_size` (int, range 8..32), `terminal.font_family` (string), `diagnostics.min_severity` (enum: `hint`/`info`/`warning`/`error`).

#### Scenario: New keys round-trip through the registry
- **WHEN** any of the new built-in keys is parsed and re-serialized
- **THEN** `ParseSettingValue` SHALL succeed for every documented value and `SerializeSettingValue` SHALL produce a value that `ParseSettingValue` accepts on the next read

#### Scenario: Hover-delay setting feeds the editor hover popup
- **WHEN** `editor.hover_delay_ms` changes
- **THEN** the editor hover popup SHALL apply the new delay on the next hover, and SHALL NOT require a restart

### Requirement: Overlay Render Path Is Allocation-Bounded

The overlay's render path SHALL build its view model on open and on user input, and SHALL NOT allocate during steady-state idle frames. Re-renders triggered solely by mouse-move within the overlay SHALL reuse the existing view model.

#### Scenario: Idle re-render does not allocate
- **WHEN** the overlay is open, no input arrives, and the cursor moves only within the overlay rectangle
- **THEN** the per-frame render SHALL reuse the cached view model and SHALL NOT allocate new strings or vectors

### Requirement: Settings Guidance Copy Uses Accurate Semantics
Settings overlay helper text SHALL use copy labels that match message intent. Text that describes baseline behavior SHALL be rendered as neutral description (or `Note` where appropriate) and SHALL NOT be labeled as a `Tip`.

#### Scenario: Behavior text is not mislabeled as tip
- **WHEN** a settings row includes explanatory text that tells users how the control works by default
- **THEN** the overlay SHALL render that text without a `Tip` label (or with a neutral `Note` label) and SHALL reserve `Tip` for optional advice only

#### Scenario: Optional advice remains a tip
- **WHEN** helper text recommends an optional workflow optimization
- **THEN** the overlay SHALL label that text as `Tip`

### Requirement: A cut setting shows whole in a tooltip
When a setting row's label or description is cut to fit, hovering the row SHALL show its whole label and description, joined by the shared fact separator, in the shell's hover tooltip after the usual delay; a row whose label and description fit SHALL show none. It SHALL be judged by the painter's own text width for that row. The tooltip SHALL wrap a line wider than the window at word boundaries rather than cut it. Between a rebuild of the rows and the next frame, hovering SHALL show no setting tooltip rather than another row's text.

#### Scenario: A long description in a narrow window
- **WHEN** the pointer rests on the Autosave row, whose description ends in an ellipsis
- **THEN** a tooltip shows "Autosave", the separator and the whole description, wrapped onto lines that fit the window

#### Scenario: A setting that fits
- **WHEN** the pointer rests on a row whose label and description are drawn whole
- **THEN** no tooltip shows
