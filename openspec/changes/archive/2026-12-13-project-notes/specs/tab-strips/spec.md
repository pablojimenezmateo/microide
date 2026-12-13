# Spec Delta

## MODIFIED Requirements

### Requirement: Editor tabs mark dirty with a dot
An editor tab whose document is unsaved SHALL show the neutral dirty dot in its close slot, and the close glyph in its place while the tab is hovered. A saved tab SHALL show the close glyph when it is active or hovered, and nothing otherwise. A tab label SHALL NOT carry a `*` prefix. The active tab SHALL carry the accent bar on its top edge, and an unfocused group's active tab SHALL use the dim text colour. A note's tab SHALL be drawn as a saved tab while its edits are waiting to be written, and SHALL show the dirty dot only after a write of the note has failed.

#### Scenario: Typing in a background tab's document does not shift labels
- **WHEN** a document open in an inactive tab becomes dirty
- **THEN** the tab label text is unchanged and a dot replaces the empty close slot

#### Scenario: The active tab is unsaved
- **WHEN** the active tab's document is unsaved and the pointer is elsewhere
- **THEN** its close slot shows the dirty dot, and hovering the tab turns the dot into the close glyph

#### Scenario: Typing in a note
- **WHEN** the user types in a note and its edits have not been written yet
- **THEN** the note's tab shows no dirty dot and its close slot is drawn as a saved tab's

### Requirement: Project tabs use the same dirty mark
A project tab SHALL keep its letter tile, SHALL mark unsaved work with the dirty dot rather than a `*` prefix, and SHALL show a remote project's host dim after the name. A note whose edits are waiting to be written SHALL NOT count as unsaved work of the project it is open in.

#### Scenario: Remote project tab
- **WHEN** a remote project `none` on `127.0.0.1` is open
- **THEN** its tab reads the tile, `none`, then `127.0.0.1` in the dim colour

#### Scenario: Only a note has edits
- **WHEN** the only document with unwritten edits in a project is a note
- **THEN** the project's tab shows no dirty dot
