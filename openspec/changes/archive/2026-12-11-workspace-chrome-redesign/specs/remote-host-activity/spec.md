## MODIFIED Requirements

### Requirement: The Host view shows the host's figures as meters
The live dock, expanded for a connected host, SHALL show, under a row naming the host and its connection state, a CPU meter (share of all CPUs, with the CPU count), a Memory meter (used of total) and one Disk meter per distinct filesystem its workspaces are on (used of total; named by mount point when there are several), then a summary row naming the server's terminal and process counts that opens the Host list. The Host list SHALL show the same host row and meters above the server's row. A figure the server does not report SHALL have no meter row.

#### Scenario: The host at a glance
- **WHEN** the dock is expanded for a connected host with one workspace
- **THEN** it lists the host with `connected`, then CPU, Memory and Disk rows each with a bar and its figure, then the summary row

#### Scenario: Two filesystems
- **WHEN** the host's workspaces are on `/` and on `/data`
- **THEN** the dock and the Host list show `Disk /` and `Disk /data`, each with its own used and total space

### Requirement: A Host view shows a connected host's activity and acts on it
The sidebar panel SHALL offer a Host list, opened only from the live dock's summary row, `Remote: Show Status` or `sidebar-show host`, with a back glyph to the last rail place. It SHALL list that host's meters and server under the host's own row, and its Workspaces, Terminals and Processes as groups with one row per item, each row carrying its figures (CPU share and memory) and what is unusual about it (no tab, exited, kept and for how long, no client) precomposed once per push. The host's activity SHALL be subscribed while the Host list is open or the dock is expanded for that host, and unsubscribed otherwise, so neither a closed list nor a folded dock causes requests or pushes. Enter on a terminal row SHALL focus the terminal tab holding that handle, or attach the terminal in a new tab when none does; Delete on a terminal or process row SHALL end it after confirmation when it is running, and SHALL instead report a terminal that another client holds; the Server row SHALL offer Stop Host Server. These actions SHALL be `ActionId`s reachable from the palette and the control channel, the terminal ones being the attach and close actions the reattach row already uses. The status bar's remote segment keeps opening the Remote menu; the headless control channel SHALL keep a text answer that includes the host's totals. An older server that reports none of the figures SHALL leave the list showing the host's row with its connection state, the server, workspaces and terminals it has with no figures and no meters, and Processes marked as not reported.

#### Scenario: A forgotten watch is found and ended
- **WHEN** a user opens the Host list on a host where a terminal closed weeks ago still runs `watch date`
- **THEN** the Terminals group lists it as `watch` with no tab and a non-zero CPU share, Enter attaches it in a new tab, and Delete with confirmation ends it so the host's `pgrep watch` finds nothing

#### Scenario: A kept language server is visible with its age
- **WHEN** a remote project's `clangd` is kept after a disconnect and the user reconnects and opens the list
- **THEN** the Processes group lists `clangd` as kept with the time since the detach and its memory

#### Scenario: No cost while hidden
- **WHEN** the Host list is closed and the dock is folded for five seconds
- **THEN** no activity request or push crosses the wire in that time

#### Scenario: An older server
- **WHEN** the host runs a server that reports no activity fields and does not know `activity/subscribe`
- **THEN** the list shows the connection, the server, workspaces and terminals it has with no figures, Processes as not reported, and no error
