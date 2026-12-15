# sidebar-rail-and-dock Specification

## Purpose
The left edge of the window is a rail of places, one panel beside it, and a live
dock under the panel. This spec fixes what the rail lists and how it overflows,
where its badges get their counts, what the dock shows folded and expanded, the
geometry of the side panes against the menu bar, the panel and the status bar,
and the rule that none of it costs a frame or a host round trip while nothing
changes.

## Requirements

### Requirement: Side panes run the full height and the panel takes the editor column
The sidebar and the right-hand debug pane SHALL run from below the menu bar (and the project tab strip when shown) to the top of the status bar, whether or not the bottom panel is shown or maximized. The bottom panel SHALL always take the editor column's x and width. Maximizing the panel SHALL only give it the editor column's height.

#### Scenario: Terminal open beside the sidebar
- **WHEN** the sidebar and the bottom panel are both visible and the panel is not maximized
- **THEN** the sidebar's bottom edge meets the status bar, and the panel's left edge is the editor column's left edge

#### Scenario: Debug pane with the terminal open
- **WHEN** the debug pane and the bottom panel are both visible
- **THEN** the debug pane runs to the status bar and the panel ends at the debug pane's left divider

### Requirement: A click on a row keeps the keyboard in its list; Enter or a double click gives it to the editor
In Files, Changes, Notes, Outline and plugin lists, a click on a row that opens something SHALL open it and keep the keyboard in the list, unless a maximized panel covers the editor column or the sidebar floats; then the editor SHALL get the keyboard. Enter or a double click on such a row SHALL open it and give the editor the keyboard. The second click counts only on the row the first click selected. A row that opens nothing (a folder, a section header) SHALL behave as before.

#### Scenario: A double click on a file
- **WHEN** the user double-clicks the Files row of `main.c`
- **THEN** `main.c` is open and the editor has the keyboard

#### Scenario: Enter on a file
- **WHEN** the user selects the Files row of `main.c` and presses Enter
- **THEN** `main.c` is open and the editor has the keyboard

#### Scenario: Enter on a folder
- **WHEN** the user selects the Files row of a folder and presses Enter
- **THEN** the folder toggles and the keyboard stays in Files

#### Scenario: A click on a change
- **WHEN** the user clicks a Changes entry
- **THEN** its diff opens and the keyboard stays in Changes

#### Scenario: Two clicks on two rows
- **WHEN** the user clicks one row and, within the double-click interval, another
- **THEN** the second row opens and the keyboard stays in the list

### Requirement: Dragging the sidebar resizes the terminal once
While the user drags the sidebar or debug pane divider, the terminal sessions in the bottom panel SHALL keep their row and column counts. On release they SHALL be resized once to the panel's new size. Showing or hiding a side pane SHALL resize them once.

#### Scenario: A long drag
- **WHEN** the user drags the sidebar divider across 200 motion events and releases
- **THEN** each visible terminal session receives exactly one resize, after the release

### Requirement: The sidebar is a rail of places and one panel
The sidebar SHALL consist of a 40 logical px icon rail and a panel showing the selected place. The rail SHALL list Files, Search, Changes, Outline, Problems, Tests and Notes, leaving out each place whose `sidebar.rail.<place>` setting is off unless it is the place shown; then a divider and each plugin sidebar view, in registration order; then Settings at the bottom. Files has no such setting. Items that do not fit the rail's height SHALL move into a ⋯ rail item, lowest rank first.

#### Scenario: Place glyphs and plugin tiles
- **WHEN** the rail is drawn with one plugin view registered
- **THEN** each built-in place draws a glyph made of the shared line and dot primitives, and the plugin view draws the first letter of its label as a tile

#### Scenario: Rail item anatomy
- **WHEN** the rail is drawn with Files active
- **THEN** every item has a tooltip with its label and bound shortcut, and Files is marked with a 2 px accent bar on its panel-side edge

#### Scenario: Switching places
- **WHEN** the user clicks the Search item on the rail
- **THEN** the panel shows Search, the Search item carries the accent bar, and no other surface changes size

#### Scenario: A short window
- **WHEN** the window is too short for every rail item
- **THEN** the items that do not fit are reachable from a ⋯ item at the bottom of the list and none is drawn clipped

#### Scenario: The Notes item
- **WHEN** the user clicks the Notes item on the rail
- **THEN** the panel shows the Notes place, the Notes item carries the accent bar, and the item never shows a badge

#### Scenario: A hidden place
- **WHEN** the user turns off the rail settings of Problems and Tests
- **THEN** neither has a rail item, a badge or a ⋯ entry, the places after them move up, and errors and test runs are still collected

#### Scenario: A hidden place opened another way
- **WHEN** Problems is hidden and the user presses Ctrl+Shift+M, picks View › Problems or picks Problems in the palette
- **THEN** the panel shows Problems and its rail item is present while it is shown, and leaves the rail when another place is shown

#### Scenario: Hiding the place shown
- **WHEN** the user turns off the rail setting of the place the panel shows, or a project is restored showing a hidden place
- **THEN** the panel keeps showing it and its rail item stays until another place is shown

### Requirement: Every place is reachable by name from the View menu and the palette
The View menu SHALL list one row per built-in place, in rail order: Files, Search, Changes, Outline, Problems, Tests and Notes. Each row SHALL be named for its place, show the place's chord where it has one, and be checked while that place is the one shown. The command palette SHALL list each place by the same name. Ctrl+Alt+N SHALL show the Notes place, as Ctrl+Alt+O shows Outline.

#### Scenario: Notes from the keyboard
- **WHEN** the user presses Ctrl+Alt+N with Files shown
- **THEN** the panel shows the Notes place, and the View menu's Notes row is checked while its Files row is not

#### Scenario: A place from the palette
- **WHEN** the user types "problems" in the command palette and presses Enter
- **THEN** the panel shows the Problems place

### Requirement: Rail badges come from kept counts
The Changes item SHALL show a badge with the working-tree change count plus conflicts. The Problems item SHALL show the error count in the error tone. The Tests item SHALL show the failed-test count. A count of zero SHALL show no badge, and a count over 99 SHALL read "99+". A badge SHALL never cover its item's glyph: each rail glyph declares how many rows at the top of its box it leaves empty, and the badge's fill SHALL end at least 1 logical px above the glyph's first inked row, start at least 1 px below the item's top, and be at most 12 px tall; it SHALL be as wide as its count plus padding, right-aligned to the accent bar, and its count SHALL be centred on the fill and clipped to it, never shrunk. Counts SHALL be read from values their producers keep up to date, never computed by scanning during a frame. A badge SHALL repaint only when its value or tone changes.

#### Scenario: A diagnostic arrives
- **WHEN** the language server publishes one new error for an open file
- **THEN** the Problems badge goes from 2 to 3, and the frame damages only that rail item

#### Scenario: A two-digit count clears the glyph
- **WHEN** the working tree goes from 2 changes to 62, then to 120, at scale 1 or 2
- **THEN** the Changes badge reads 62, then 99+, every pixel of the branch glyph stays visible, and each frame paints what a full repaint paints

### Requirement: The live dock shows what is happening
The sidebar SHALL end in a live dock when, and only when, a program status record exists in any open project or the current project's host is connected.

Folded, it SHALL be one `kHeaderHeight` line; expanded, it SHALL show the Agents roster (`program-status-agents`) and, for a connected host, the host's rows. The expanded dock SHALL take at most its share of the sidebar's height, 40 % until the user drags it, and scroll inside: a wheel over it and a drag of its scrollbar scroll it alone, and a selection that moves on its own is scrolled into view. The top edge of the expanded dock SHALL be a divider: a hit pad wider than its hairline, the vertical resize cursor, and `divider:dock` in the `ui` query. Dragging it SHALL set the dock's share of the sidebar; a double click SHALL restore 40 %. The dock SHALL never be taller than its rows need, never shorter than its header and one row, and SHALL always leave the place above it its header and three whole rows of its list. Folded or expanded, and the share, SHALL persist per project, and clicking the dock's header line SHALL toggle it.

A status record needs the user while it is `blocked`, or while it is `done` or `error` and not yet seen. Every count of what needs the user (the folded line, a roster group's header) SHALL count such records, never the terminals that hold them, so the folded line equals the sum of the group headers.

The folded line's facts SHALL run from the most important, the count of what needs the user, to the least; when the line does not fit, whole facts SHALL be left out from its end, so the count is the last to go.

#### Scenario: Giving the dock more room
- **WHEN** twelve agents report in a 1440x900 window and the user drags the dock's top edge up to the middle of the sidebar
- **THEN** the dock takes half the sidebar and shows more of the roster, the place above keeps at least its header and three whole rows of its list, no terminal is resized, and the project restores the dock at half the sidebar after a restart

#### Scenario: One terminal with two records that need the user
- **WHEN** one terminal reports a `blocked` record and a failed `lint` record the user has not seen
- **THEN** the folded line reads "2 need you" and the terminal's group header reads "2 need you"

#### Scenario: Folded line
- **WHEN** the dock is folded with one record working and a connected host
- **THEN** its one line shows how many records need the user, or how many are working when none does, and the host's name with its connection state

#### Scenario: A folded line too long for the sidebar
- **WHEN** the folded line reads "2 need you · qa-local connected" in a sidebar too narrow for all of it
- **THEN** it reads "2 need you": a fact that does not fit is left out whole, from the end, and never cut inside; only the count, when it alone does not fit, ends in an ellipsis

#### Scenario: Expanded with a host
- **WHEN** the dock is expanded for a project whose host is connected
- **THEN** it shows the Agents roster, then the host row, its meters and a summary row naming the server's terminal and process counts

#### Scenario: Nothing to report
- **WHEN** no terminal in any open project has a status record and the project is local
- **THEN** the dock is absent, the panel takes the sidebar's full height, and no dock unit is committed

#### Scenario: An agent blocks while the dock is folded
- **WHEN** a terminal reports `blocked` while the dock is folded
- **THEN** the folded line reads "1 needs you" beside an accent dot and the dock does not expand by itself

### Requirement: A folded dock costs no host traffic
A folded dock SHALL show no meters and SHALL NOT subscribe to host activity. The dock SHALL subscribe while expanded with a connected host, and unsubscribe when folded, hidden or disconnected.

#### Scenario: Folded for a minute
- **WHEN** the dock stays folded for 60 seconds with a host connected
- **THEN** no activity request or push crosses the wire in that time

### Requirement: No view appears on its own
The panel SHALL change place only on a user action or a command. The Host list SHALL open in the panel only from the dock's summary row, `Remote: Show Status` or `sidebar-show host`, with a back glyph in its header that returns to the last rail place. It SHALL have no rail item.

#### Scenario: A host connects
- **WHEN** a remote project's host connects while the panel shows Files
- **THEN** the panel still shows Files and the dock appears with the host's line

#### Scenario: Back from the Host list
- **WHEN** the user opened the Host list from the dock while on Search and then activates the back glyph
- **THEN** the panel shows Search again

### Requirement: Retired view ids still resolve
`sidebar-show` and every command that names a sidebar view SHALL accept the retired ids:
- `agents` expands the dock and focuses its roster;
- `host` opens the Host list;
- `host-changes` opens Changes at Changed on Host;
- `conflicts` opens Changes at Host Conflicts.

A persisted sidebar view id that names a retired view SHALL restore as Files. The default place SHALL be Files. The persisted format SHALL NOT change.

#### Scenario: An old script
- **WHEN** a control client sends `sidebar-show agents`
- **THEN** the reply is ok, the dock is expanded and its first row is selected

#### Scenario: A session saved by an older build
- **WHEN** a project whose saved sidebar view is `agents` is opened
- **THEN** the panel shows Files and no error is reported

### Requirement: The rail and dock cost nothing when settled
With no input, no status change and no host push, a frame SHALL derive no damage from the rail, the panel header or the dock, and building their view models SHALL not allocate.

#### Scenario: An idle window
- **WHEN** the window sits idle with the dock expanded on a local project with one working agent whose record does not change
- **THEN** the settled frame derives no damage and the allocation counter does not move for these surfaces
