## ADDED Requirements

### Requirement: Keyboard shortcuts are a table tab
`keyboard-shortcuts` SHALL open or focus a Keyboard Shortcuts editor tab that lists one row per binding with three columns: command label, key chord, and when-context. A view's single-key bindings SHALL be individual rows whose when-context names the view. The tab SHALL have a filter input that matches the command label, the chord text and the when-context, and a count of matching rows.

#### Scenario: A view's single-key bindings are rows
- **WHEN** the user filters the tab for `stage`
- **THEN** one row reads `Git: Stage File` with the key `s` and the context `Changes view focused`, rather than a sentence that lists every Changes key

### Requirement: Shortcuts can be filtered by pressing them
The tab SHALL offer a Record keys toggle. While it is on, the next chord the user presses SHALL become the filter and SHALL NOT run its command.

#### Scenario: Finding what a chord does
- **WHEN** Record keys is on and the user presses Ctrl+K
- **THEN** the tab lists the bindings that start with Ctrl+K and no command runs

### Requirement: About is a small dialog
`about` SHALL open a small dialog that shows the version, build date, SDL version, video driver and UI scale, with a Copy version info button and a Close button. It SHALL NOT share a surface with the shortcuts list. The Help menu SHALL list Keyboard Shortcuts and About as separate items.

#### Scenario: Copying version info
- **WHEN** the user presses Copy version info
- **THEN** the clipboard holds the version, build date, SDL version, video driver and scale as one line each
