# program-status-agents Specification

## Purpose
TBD - created by archiving change program-status-agents. Update Purpose after archive.

## Requirements

### Requirement: Terminals keep OSC 7501 program status records

A terminal SHALL parse OSC 7501 reports as the Program Status Protocol specifies:
`key=value` pairs separated by `:`, `msg` and `title` base64, records keyed by id
with `/` children, a report replacing its record whole, `clear` removing the
addressed record and its descendants. A pair whose key or value breaks the
protocol's character set SHALL be skipped.

#### Scenario: Clear removes a subtree
- **WHEN** records `deploy`, `deploy/us-east` and `deploy/eu-west` exist and the program sends `state=clear:id=deploy`
- **THEN** none of the three remains

### Requirement: Reports outside the protocol's limits are ignored

A report SHALL be ignored whole when it breaks a length limit, carries invalid
base64, decodes to a control character or names an unknown state. At most 256 records SHALL
be kept per terminal, the least recently updated evicted. `OSC 7501 ; ?` SHALL be
answered with `OSC 7501 ; ? ST`.

#### Scenario: A malformed report changes nothing
- **WHEN** a program sends a report whose `msg` is not base64
- **THEN** the terminal's records are as they were

### Requirement: Transient records end with their program

`working`, `blocked` and `idle` records SHALL be removed when the terminal's process
exits or a new shell prompt begins (OSC 133 `A`); `done` and `error` SHALL remain
until replaced or cleared. A full reset (RIS) SHALL remove every record.

#### Scenario: An agent exits to the shell
- **WHEN** a program reported `working` and the shell then prints its prompt with OSC 133 A
- **THEN** the record is gone

### Requirement: Host terminals carry their records to every client

A host terminal (local host server or remote host) SHALL send its whole record table
to a client whenever the table changed since that client last received it, and on
attach.

#### Scenario: Reattach shows the agent that is waiting
- **WHEN** a remote agent reported `blocked` while no client was attached and a client attaches
- **THEN** the client's Agents view lists it as blocked

### Requirement: The Agents view lists who needs the user across projects

The sidebar's live dock (`sidebar-rail-and-dock`) SHALL hold an Agents roster listing every terminal pane with a record in every open project, grouped by project and marked local or remote as the project tab is. Groups holding a pane that needs the user SHALL sort first; rows SHALL sort blocked, unseen error, unseen done, working, idle, seen error, seen done. A row's title SHALL wrap at word boundaries to the sidebar's width, with its description wrapped below it, so no part of either is cut off; a fact after a ` · ` that fits on a line of its own SHALL move whole to the next line rather than break, so a place reads `2 of 3` on one line. A row SHALL be named, in this order, by the title its records give; else by its terminal tab's title as the tab strip shows it (with the host prefix when local and host terminals mix) when that title is not the default one, that is when the program set it or the user renamed the tab; else by the app name its records give; else by the tab's default title. When two or more of a project's rows would read the same by this rule, whatever step named them, each such row SHALL add its place among them in tab order, "taskflow · 2 of 3", while a name no other row has stays bare. A desktop alert SHALL name its agent the same way ("<name> needs you", "finished", "failed"), except that a child record with its own title is named by that title. The alert SHALL put the terminal tab's title before the name only when the name did not come from that title, so a tab titled `Theme revamp` alerts "Theme revamp needs you", and the same tab with a record titled `Reviewer` alerts "Theme revamp: Reviewer needs you". The order of rows SHALL NOT depend on their names, so a title that changes never moves a row. The tabs themselves SHALL NOT change. Activating a row SHALL bring its project forward, show its terminal tab and focus its pane. The folded dock SHALL show how many records need the user.

#### Scenario: A long report stays readable in a narrow sidebar
- **WHEN** an agent reports a message longer than the sidebar is wide and the dock is expanded
- **THEN** its row shows the title, then every word of the message on the lines below it, and clicking any of those lines activates the row

#### Scenario: Two terminals with one title
- **WHEN** two terminal tabs of a project are both titled `taskflow` and each runs an agent that reports no app name
- **THEN** their rows read `taskflow · 1 of 2` and `taskflow · 2 of 2` in tab order; renaming the second tab to `server` makes the rows read `taskflow` and `server`

#### Scenario: An agent that reports an app name in a tab it titled
- **WHEN** two terminals run an agent that reports the app `claude-code` and no title, and the first agent sets its terminal's title to `Fix the parser` with OSC 2 while the second sets none
- **THEN** the first row reads `Fix the parser` exactly as its tab shows it, the second reads `claude-code`, and when the first agent changes its title the row follows without moving

#### Scenario: A blocked agent in a background project
- **WHEN** a terminal in a project that is not in front reports `blocked`
- **THEN** the roster lists it first, the folded dock line counts it, the project tab and the terminal tab show the needs-you mark, and clicking the row brings that project forward with that terminal focused

### Requirement: A record needs the user until it is seen

A record SHALL need the user when it is `blocked`, or `done`/`error` and not yet
seen. It is seen once its terminal tab was shown while the window had the focus; a
seen row SHALL be dimmed and stay listed. The project and terminal tabs holding a record that
needs the user SHALL carry the needs-you mark.

#### Scenario: A finished agent once looked at
- **WHEN** a terminal reported `done` and the user shows that terminal tab with the window focused
- **THEN** its row is dimmed, the needs-you marks for it clear, and the row stays until the program replaces or clears it

### Requirement: No program status costs nothing

With no program reporting, the terminal tick SHALL not allocate, copy records or
rebuild the view for program status.

#### Scenario: Idle terminals
- **WHEN** terminals print output that contains no OSC 7501 report
- **THEN** the roster is not rebuilt and no frame is requested on its account

### Requirement: The Agents view follows the user into the agent's project

When the dock is expanded and the user activates a row of another project, the project brought forward SHALL show its sidebar with the dock expanded, at the width the sidebar had in the project the user came from, even when that project's sidebar was hidden. That sidebar state SHALL stay with the project brought forward. The panel's maximized state SHALL NOT follow. `agents-focus` run while the dock is folded or the sidebar hidden SHALL leave the target project's sidebar as it was.

#### Scenario: An agent in a project with a hidden sidebar and a maximized panel
- **WHEN** the dock is expanded in project A and the user clicks a row of project B, whose sidebar is hidden and whose panel is maximized
- **THEN** B comes forward with its sidebar shown at A's width and its dock expanded beside its maximized panel, and the row's terminal pane holds the keyboard

#### Scenario: The command without the roster
- **WHEN** the sidebar is hidden in project A and the user runs `agents-focus` for a terminal of project B, whose sidebar is hidden
- **THEN** B comes forward with that terminal focused and its sidebar still hidden
