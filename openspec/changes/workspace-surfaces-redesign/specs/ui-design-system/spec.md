## ADDED Requirements

### Requirement: UI sizes come from one token header
Every size used by workspace chrome (row, header and control heights, glyph button, banner, rail, gaps, accent bar, popup width) SHALL be a named token in `src/workspace/UiMetrics.h`, in layout units scaled by the UI scale. Render, layout and view-model code SHALL NOT declare its own size constants for chrome. Existing constants SHALL be migrated by a count that only goes down.

#### Scenario: A new surface needs a row height
- **WHEN** a new sidebar list is added
- **THEN** it uses `kRowHeight` and declares no row-height constant of its own

#### Scenario: The size-literal count ratchets down
- **WHEN** the architecture rules run
- **THEN** the count of `constexpr float k…` size constants in `src/workspace` outside `UiMetrics.h` SHALL be at or below the cap recorded in the rule, and the cap SHALL only be lowered

### Requirement: Colours come from theme roles
Workspace chrome SHALL take every colour from a `render::Theme` role. Tones (info, warning, error, accent, muted) SHALL map to existing roles (`accent`, `diagnostic_info`, `diagnostic_warning`, `diagnostic_error`, `text_muted`), and banner and toast backgrounds SHALL be derived from those roles in one helper, not chosen per surface. `SDL_Color` literals in `src/workspace` SHALL NOT increase beyond the recorded cap.

#### Scenario: A warning banner's colours
- **WHEN** a warning banner is painted
- **THEN** its background, text and button border come from the one tone helper applied to `diagnostic_warning`, under every colour scheme

### Requirement: Chrome is built from catalogued components
Workspace chrome SHALL be composed from catalogued components, each with one owner and one paint. A surface that needs something the catalog lacks SHALL add a component, not a one-off.

#### Scenario: The catalog
- **WHEN** `guidelines/ui-shell.md` is read
- **THEN** it documents each of these components with its states and tokens:

| component | owner |
| --- | --- |
| buttons (primary, glyph, toggle) | `ToolbarLayout` |
| list row (glyph, label, detail, right side, kind letter) | — |
| section header | — |
| empty-state row | `EmptyStateRow` |
| banner | the editor banner strip |
| toast | `NotificationService` |
| popup frame | — |
| picker | `PickerLayout` |
| field with inline toggles | `SingleLineEditor` plus `FindWidgetLayout` toggles |
| tab | — |
| menu | — |
| status segment | — |
| glyph | `WorkspaceShellRenderPrimitives.h` |

#### Scenario: A header action
- **WHEN** a view adds a header action
- **THEN** it is a `ToolbarLayout` item, and `CheckHeaderActionsUseToolbarLayout` fails a hand-drawn button in a header

#### Scenario: A persistent state
- **WHEN** a surface needs to show a state that lasts until its cause clears
- **THEN** it adds an `EditorBannerState::Kind`, and an architecture rule fails a banner-like strip painted elsewhere

### Requirement: A gallery renders every component in every state
A hidden Component Gallery tab (`ui-gallery`, not listed in menus) SHALL render each catalogued component in each of its states: default, hover, focused, disabled, toggled, error and dirty where they apply. The `qa` and `qa-scale` lanes SHALL capture it with the redraw verifier on.

#### Scenario: Gallery at scale 2.0
- **WHEN** the `qa-scale` lane opens `ui-gallery` at 2.0
- **THEN** every component renders with no redraw-verifier finding, and the capture is kept as the lane's artifact
