## RENAMED Requirements

- FROM: `### Requirement: Host-Owned Modal Settings Overlay`
- TO: `### Requirement: Host-Owned Settings Tab`

## MODIFIED Requirements

### Requirement: Host-Owned Settings Tab

MicroIDE SHALL expose a host-owned Settings view reachable from the menu bar (Help → Settings…), the rail's Settings item, and a keyboard accelerator. The view SHALL open as an editor tab in the focused editor group, or focus the existing Settings tab; it SHALL NOT render as a modal overlay, SHALL NOT spawn an OS dialog, and SHALL close like any tab.

#### Scenario: Overlay opens and consumes input focus
- **WHEN** the user invokes the Settings action
- **THEN** a Settings tab opens in the focused editor group with keyboard focus in its filter input, and the editor column's full height is available to it whether or not the bottom panel is open

#### Scenario: Overlay is host-owned
- **WHEN** the source tree is searched for settings rendering
- **THEN** the view's rendering SHALL be owned by `SettingsViewService` and SHALL NOT be replaceable by a plugin

### Requirement: Overlay Lists All Settings With Type-Aware Editors

The Settings view SHALL list every entry returned by `AllSettingInfos(plugin_host)` under its category (built-in categories, then plugins), with a category list showing each category's count of matching rows. A header pick-one control SHALL select the write scope (User or Project) for the whole view, its chosen segment marked with the accent bar; rows SHALL NOT carry a per-row scope button. Each entry SHALL render its name, a one-line description, and a type-aware editor: toggle for `Bool`, integer stepper for `Int`, numeric stepper for `Float`, dropdown for `Enum`, and single-line text input for `String`. A row whose effective value differs from its default SHALL show a neutral dot and a reset glyph, and SHALL NOT show the accent bar. A Modified only filter SHALL list just those rows.

#### Scenario: Built-in setting renders with the right editor
- **WHEN** a built-in setting of type `Bool` is rendered
- **THEN** the row SHALL render a toggle whose state reflects the current value, and changing the toggle SHALL persist immediately through `PersistenceService` in the selected scope

#### Scenario: Enum setting shows declared values only
- **WHEN** a setting of type `Enum` is rendered
- **THEN** the dropdown SHALL list exactly the declared `enum_values`, SHALL preselect the current value, and the view SHALL NOT accept arbitrary text input for that setting

#### Scenario: Reset to default
- **WHEN** the user activates a modified row's reset glyph
- **THEN** the view SHALL restore the spec's default value in the selected scope, persist it, and remove the row's dot and reset glyph

#### Scenario: Modified only
- **WHEN** the user turns on Modified only
- **THEN** only rows whose effective value differs from the default are listed, and the category counts reflect that filter
