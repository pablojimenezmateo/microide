# keyboard-shortcuts-view Specification

## Purpose
Keyboard Shortcuts is an editor tab that lists every command with its keys and
its condition, filtered by text or by chord; About is a prompt. This spec fixes
both, and the Help menu items that open them.

## Requirements

### Requirement: Keyboard shortcuts are a table tab
`keyboard-shortcuts` SHALL open or focus a Keyboard Shortcuts editor tab that lists one row per binding with three columns: command label, key chord, and when-context. A view's single-key bindings SHALL be individual rows whose when-context names the view. The tab SHALL have a filter input that matches the command label, the chord text and the when-context, and a count of matching rows at the filter's right. The tab SHALL NOT repeat its name in a header of its own.

#### Scenario: A view's single-key bindings are rows
- **WHEN** the user filters the tab for `rename`
- **THEN** one row reads `Rename…` with the key `F2` and the context `Files view focused`, rather than a sentence that lists every Files view key

#### Scenario: The tab's name is said once
- **WHEN** the Keyboard Shortcuts tab is shown
- **THEN** its name appears on the tab and in the breadcrumb only, the filter is its first row, and the count (`159 shortcuts`) is drawn at the filter's right

### Requirement: Shortcuts can be filtered by chord text
The filter SHALL match a chord written as text, so the user can find what a chord does without a key-capture mode. The tab SHALL NOT have a record-keys toggle.

#### Scenario: Finding what a chord does
- **WHEN** the user types `ctrl+k` in the filter
- **THEN** the tab lists the bindings that start with Ctrl+K and no command runs

### Requirement: About uses the prompt surface
`about` SHALL show the version, build date, SDL version, video driver and UI scale on the existing prompt surface, with a Copy version info text action. It SHALL NOT add a dialog component and SHALL NOT share a surface with the shortcuts list. The Help menu SHALL list Keyboard Shortcuts and About as separate items.

#### Scenario: Copying version info
- **WHEN** the user activates Copy version info
- **THEN** the clipboard holds the version, build date, SDL version, video driver and scale as one line each
