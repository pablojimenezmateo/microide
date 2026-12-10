## ADDED Requirements

### Requirement: Editor tabs mark dirty with a dot
An editor tab SHALL show the close glyph when it is active or hovered. Otherwise it SHALL show a dirty-dot glyph when the document is unsaved, and nothing when it is saved. A tab label SHALL NOT carry a `*` prefix. The active tab SHALL carry a 2 px accent top edge, and an unfocused group's active tab SHALL use the dim text colour.

#### Scenario: Typing in a background tab's document does not shift labels
- **WHEN** a document open in an inactive tab becomes dirty
- **THEN** the tab label text is unchanged and a dot replaces the empty close slot

### Requirement: Overflowed tabs are one list
When a group's tabs do not fit, the strip SHALL scroll to keep the active tab visible and SHALL show one trailing button reading the number of hidden tabs, which opens a list of them. The leading and trailing counters SHALL be removed.

#### Scenario: Five hidden tabs
- **WHEN** five tabs of a group are out of view
- **THEN** one button at the end of the strip reads `5` with a chevron, and choosing a row activates that tab

### Requirement: Terminal tabs are titled by what runs in them
A terminal tab's title SHALL be, in priority order: the user's explicit name, the title set by the program (OSC 0 or 2), the foreground process name when it is not the shell, and the working folder's basename. Title changes SHALL be coalesced to one per frame. A terminal tab SHALL show only two marks: an accent dot when output arrived while the tab was in the background, and an error-tone prompt glyph with the exit code when the last command failed and shell integration reported it.

#### Scenario: Three shells are distinguishable
- **WHEN** one terminal holds an idle shell in `taskflow`, a second runs `python3` and a third runs `htop`
- **THEN** the tabs read `taskflow`, `python3` and `htop`

### Requirement: Output channels open on request, after a divider
Output channel tabs SHALL sit after a divider in the panel strip, with a list glyph, and SHALL open only when the user asks (a Details action, Show Output, the palette). Writing to a channel SHALL NOT open or focus its tab.

#### Scenario: A failing git operation
- **WHEN** `git push` fails
- **THEN** the Git output channel receives the output, and no Git tab opens until the user presses Details

### Requirement: Project tabs use the same dirty mark
A project tab SHALL keep its letter tile, SHALL mark unsaved work with the dirty dot rather than a `*` prefix, and SHALL show a remote project's host dim after the name.

#### Scenario: Remote project tab
- **WHEN** a remote project `none` on `127.0.0.1` is open
- **THEN** its tab reads the tile, `none`, then `127.0.0.1` in the dim colour
