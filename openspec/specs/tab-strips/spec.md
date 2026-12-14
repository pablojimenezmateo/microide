# tab-strips Specification

## Purpose
The editor, project and panel strips share one tab. This spec fixes its marks
(the close glyph, the unsaved dot, a terminal's attention and failed-exit marks),
how a terminal tab is titled, where output channels sit and when they open, and
the one hidden-tabs list that replaces per-strip overflow counters.

## Requirements

### Requirement: Editor tabs mark dirty with a dot
An editor tab whose document is unsaved SHALL show the neutral dirty dot in its close slot, and the close glyph in its place while the tab is hovered. A saved tab SHALL show the close glyph when it is active or hovered, and nothing otherwise. A tab label SHALL NOT carry a `*` prefix. The active tab SHALL carry the accent bar on its top edge, and an unfocused group's active tab SHALL use the dim text colour.

#### Scenario: Typing in a background tab's document does not shift labels
- **WHEN** a document open in an inactive tab becomes dirty
- **THEN** the tab label text is unchanged and a dot replaces the empty close slot

#### Scenario: The active tab is unsaved
- **WHEN** the active tab's document is unsaved and the pointer is elsewhere
- **THEN** its close slot shows the dirty dot, and hovering the tab turns the dot into the close glyph

### Requirement: A note's tab is unsaved only after a failed write
A note's tab SHALL be drawn as a saved tab while its edits are waiting to be written, and SHALL show the dirty dot only after a write of the note has failed.

#### Scenario: Typing in a note
- **WHEN** the user types in a note and its edits have not been written yet
- **THEN** the note's tab shows no dirty dot and its close slot is drawn as a saved tab's

### Requirement: Overflowed tabs are one list
When a group's tabs do not fit, the strip SHALL scroll to keep the active tab visible and SHALL show one trailing button reading the number of hidden tabs, which opens a list of them. The leading and trailing counters SHALL be removed.

#### Scenario: Five hidden tabs
- **WHEN** five tabs of a group are out of view
- **THEN** one button at the end of the strip reads `5` with a chevron, and choosing a row activates that tab

### Requirement: Terminal tabs are titled by what runs in them
A terminal tab's title SHALL be, in priority order: the user's explicit name, the title set by the program (OSC 0 or 2), the command the terminal was started with (when it was started with one), and the working folder's basename. Title changes SHALL be coalesced to one per frame.

#### Scenario: Three shells are distinguishable
- **WHEN** one terminal holds a shell in `taskflow`, a second holds a shell in `docs`, and a third runs `htop`, which sets its title
- **THEN** the tabs read `taskflow`, `docs` and `htop`

#### Scenario: A program that sets no title
- **WHEN** a shell in `taskflow` runs a program that never sets a terminal title
- **THEN** the tab keeps reading `taskflow`, and the host looks up no foreground process to rename it

### Requirement: Terminal tabs carry at most two marks
A terminal tab SHALL show only two marks: an accent dot when output arrived, a bell rang or a program asked for the user while the tab was in the background, and an error-tone prompt glyph with the exit code while the last command failed and shell integration reported it.

#### Scenario: A failed command
- **WHEN** shell integration reports that the last command exited with 127
- **THEN** the tab shows the error-tone prompt glyph with `127`, until a command succeeds

### Requirement: Output channels open on request, after a divider
Output channel tabs SHALL sit after a divider in the panel strip, with a list glyph, and SHALL open only when the user asks (a Details action, Show Output, the palette). Writing to a channel SHALL NOT open or focus its tab.

#### Scenario: A failing git operation
- **WHEN** `git push` fails
- **THEN** the Git output channel receives the output, and no Git tab opens until the user presses Details

### Requirement: Project tabs use the same dirty mark
A project tab SHALL keep its letter tile, SHALL mark unsaved work with the dirty dot rather than a `*` prefix, and SHALL show a remote project's host dim after the name. A note whose edits are waiting to be written SHALL NOT count as unsaved work of the project it is open in.

#### Scenario: Remote project tab
- **WHEN** a remote project `none` on `127.0.0.1` is open
- **THEN** its tab reads the tile, `none`, then `127.0.0.1` in the dim colour

#### Scenario: Only a note has edits
- **WHEN** the only document with unwritten edits in a project is a note
- **THEN** the project's tab shows no dirty dot

### Requirement: A diff tab is told from its file's tab
A compare or merge tab, including a review diff, SHALL show the branch glyph of the Changes place before its title, always, not only when another tab shares the title. Its tooltip SHALL read the file's path followed by both sides as its breadcrumb names them (`src/main.cpp · HEAD → Working tree`). A file's own tab carries no glyph, and its tooltip is its path.

#### Scenario: A file and its diff are both open
- **WHEN** `src/main.cpp` is open and the user opens its diff from the Changes list
- **THEN** the strip holds two tabs titled `main.cpp`; the diff's has the branch glyph before its title, and hovering it reads `src/main.cpp · HEAD → Working tree`
