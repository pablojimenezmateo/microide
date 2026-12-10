# bottom-panel-maximize Specification

## Purpose
Defines what a maximized bottom panel covers, which surfaces stay beside it, and
which user moves restore it to its regular height.

## Requirements

### Requirement: A maximized panel takes the editor column

`Maximize Panel` SHALL give the bottom panel the room of the editor column: the
editor tab strip, the breadcrumb and the editor, from under the project strip down to
the status bar. A hidden panel SHALL never be laid out maximized, and a maximized
panel SHALL have no resize handle.

#### Scenario: Maximizing with the sidebar open
- **WHEN** the sidebar is visible and the user runs `Maximize Panel`
- **THEN** the panel starts at the sidebar's right edge, reaches from the project strip to the status bar, and the editor tab strip, breadcrumb and editor have no height

#### Scenario: Maximizing with the sidebar hidden
- **WHEN** the sidebar is hidden and the user runs `Maximize Panel`
- **THEN** the panel spans the window's width between the project strip and the status bar

### Requirement: The sidebar, the debug pane and the status bar stay beside a maximized panel

Maximizing the panel SHALL NOT change whether the sidebar, the right-hand debug pane
or the status bar is shown, nor their width. While the panel is maximized the sidebar
and the debug pane SHALL reach from the project strip to the status bar, and the
status bar SHALL show the segments it shows otherwise.

#### Scenario: The status bar under a maximized panel
- **WHEN** `ui.show_status_bar` is true and the panel is maximized
- **THEN** the status bar keeps its height along the window's bottom edge with the same segments as before maximizing

#### Scenario: Toggling the sidebar under a maximized panel
- **WHEN** the panel is maximized and the user shows or hides the sidebar
- **THEN** the panel stays maximized and takes or gives back the sidebar's width

### Requirement: Only the editor restores a maximized panel

A maximized panel SHALL restore to its regular height when the editor takes the
keyboard or an overlay that belongs to the editor opens, and when the user runs
`Maximize Panel` again. The sidebar or the debug pane taking the keyboard, and a
centred quick-open overlay, SHALL leave it maximized.

#### Scenario: A file opened from the sidebar
- **WHEN** the panel is maximized and the user opens a file from the sidebar
- **THEN** the editor takes the keyboard and the panel restores, showing the file

#### Scenario: The sidebar takes the keyboard
- **WHEN** the panel is maximized and the user focuses the sidebar
- **THEN** the panel stays maximized and the sidebar holds the keyboard

### Requirement: Maximized is a per-project state

Whether the panel is maximized SHALL belong to the project and be restored with its
session. Bringing another project forward, by any route, SHALL show that project's
panel as it was left and SHALL NOT change the maximized state of either project.

#### Scenario: Two projects, one maximized
- **WHEN** project A's panel is maximized, project B's is not, and the user switches from A to B and back
- **THEN** B shows its panel at its regular height and A shows its panel maximized
