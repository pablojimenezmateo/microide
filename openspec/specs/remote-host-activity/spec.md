# remote-host-activity Specification

## Purpose
What a connected host runs for microide -- its server, workspaces, terminals and processes, with their CPU and memory -- accounted for by the server, pushed only while someone looks, and shown and acted on from the client's Host view (dev-docs/design/remote-projects.md § 6.12, § 7.9a).

## Requirements

### Requirement: The server accounts for everything it runs
`server/status` SHALL report, in addition to what it reports today and to the terminal listing, per workspace its attached clients, open terminals, live processes, manifest file count, hashed file count, watch mode and the free and total bytes of the filesystem its root is on (one `statvfs` per workspace per reply, not `/proc`); per terminal its shell pid and scrollback line count; per process its handle, workspace root, argv (bounded at spawn), pid, current directory, whether it is kept past a detach and since when, exited flag and buffered output bytes. When asked with `activity`, or in a subscription push, the reply SHALL also carry the server's uptime, resident memory and CPU share, and per terminal and per process the resident memory and CPU share of the pid and every process under it, from one `/proc` sample; CPU share SHALL be the difference between this sample and the previous one for that pid, reported as not available on the first sample. The server SHALL sample only for a request that asks for activity or while at least one connection is subscribed to `activity/subscribe`, pushing `activity/changed` to subscribers on a fixed cadence and stopping with the last unsubscribe or connection close; an unsubscribed, unasked server SHALL read `/proc` not at all. Every added field SHALL be additive to the protocol, and the client SHALL decode each as untrusted, treating a missing or malformed field as not reported.

#### Scenario: A build under a host terminal is attributed to it
- **WHEN** a host terminal's shell runs `make -j8` and a client is subscribed to activity
- **THEN** the second push lists that terminal with a CPU share near the cores the build is using and a resident size that includes the compilers, and the terminal's row names the terminal, not the compilers

#### Scenario: A filling disk is visible
- **WHEN** the filesystem a workspace is on has less free space than a tenth of its size or 10 GB, whichever is less
- **THEN** that filesystem's Disk meter in the Host view is red, the workspace's row in `microide-server status` reads `low disk:` before the free figure, and a server that reports no figure shows none

#### Scenario: An idle server does no accounting
- **WHEN** no client is subscribed and none asks for activity for an hour
- **THEN** the server reads `/proc` zero times in that hour

#### Scenario: The last subscriber stops the sampling
- **WHEN** the only subscribed client unsubscribes, or its connection closes
- **THEN** no further push is sent and the sampler stops

### Requirement: A Host view shows a connected host's activity and acts on it
The sidebar panel SHALL offer a Host list, opened only from the live dock's summary row, `Remote: Show Status` or `sidebar-show host`, with a back glyph to the last rail place. It SHALL list that host's meters and server under the host's own row, and its Workspaces, Terminals and Processes as groups with one row per item, each row carrying its figures (CPU share and memory) and what is unusual about it (no tab, exited, kept and for how long, no client) precomposed once per push. The host's activity SHALL be subscribed while the Host list is open or the dock is expanded for that host, and unsubscribed otherwise, so neither a closed list nor a folded dock causes requests or pushes. Enter on a terminal row SHALL focus the terminal tab holding that handle, or attach the terminal in a new tab when none does; Delete on a terminal or process row SHALL end it after confirmation when it is running, and SHALL instead report a terminal that another client holds; opening the Server row SHALL ask to stop the server, or to restart it while a newer server is installed and waiting, when the row SHALL read `Server <running> · restart for <waiting>`. These actions SHALL be `ActionId`s reachable from the palette and the control channel, the terminal ones being the attach and close actions the reattach row already uses. The status bar's remote segment keeps opening the Remote menu; the headless control channel SHALL keep a text answer that includes the host's totals. An older server that reports none of the figures SHALL leave the list showing the host's row with its connection state, the server, workspaces and terminals it has with no figures and no meters, and Processes marked as not reported.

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

### Requirement: Stopping or restarting the host server asks first when it would end something
Remote › Stop Host Server, `remote-stop-server`, `Remote: Restart Host Server`, the update notice's Restart Server and the Server row SHALL open, in the same frame as the action, a confirmation titled "Stop the microide server on <host>?" or, for a restart, "Restart the microide server on <host> to switch to <release>?" (without the release when none waits). Its body SHALL say what ends: "This ends its N terminals and M processes.", with singular forms and only the kinds that run, counting every running terminal and process the server holds, other clients' and kept ones included. The counts SHALL come from the Host list's live activity subscription for this connection when there is one; otherwise the body SHALL read "This ends every terminal and process running on <host>." and the app SHALL ask `server/status`, replacing only the body when the answer comes ("Nothing is running on <host>." when it is empty) and doing nothing when the prompt has closed. The selection and the buttons SHALL NOT move when the body changes. A restart's body SHALL add "microide then reconnects and starts <release>." The actions SHALL be "Stop Server" or "Restart Server", selected, and Cancel; Enter, Escape, Tab and the arrows SHALL behave as in Delete's confirmation. When the live counts say nothing runs, the server SHALL stop with no prompt. A stop SHALL first disconnect every open project on that host, whose status SHALL read "You stopped the server; Reconnect starts it", and they SHALL stay disconnected, raising no banner, until the user reconnects, which starts the installed server. After a restart the connection's reconnect SHALL start the installed server, so a restart ends on the new release without the user acting.

#### Scenario: Stopping a server with work on it
- **WHEN** the user picks Remote › Stop Host Server on a host running 5 terminals and 2 processes, with the Host list open
- **THEN** the prompt opens at once reading "This ends its 5 terminals and 2 processes.", and Cancel leaves everything running

#### Scenario: Counts arrive while the prompt is up
- **WHEN** the Host list is closed and the user runs `remote-stop-server dev@box`
- **THEN** the prompt opens at once with the every-terminal-and-process body, and the body alone changes to the counts when the host answers

#### Scenario: A stopped server stays stopped
- **WHEN** the user confirms Stop Server on the host of an open project
- **THEN** the project is disconnected and reads "You stopped the server; Reconnect starts it", the server is not started again by itself, and Reconnect starts a new server and connects to it

#### Scenario: Restarting to the waiting release
- **WHEN** the user confirms Restart Server on a host whose server is older than the installed one
- **THEN** the server stops, microide reconnects by itself, and the host runs the new release

### Requirement: The server reports the host's own figures
When asked with `activity`, or in a subscription push, `server/status` SHALL also carry the host's online CPU count, its CPU share over all CPUs since the previous sample, its total and available memory, and per workspace the mount point of its filesystem. A reply not asked for activity SHALL carry none of these and SHALL read neither `/proc/stat` nor `/proc/meminfo`. `microide-server status` SHALL print the host's figures on a line of their own.

#### Scenario: A busy host
- **WHEN** a client is subscribed to activity on a 16-CPU host where a build keeps four CPUs busy
- **THEN** the second push reports 16 CPUs and a CPU share near a quarter, with the memory in use

#### Scenario: A status nobody asked activity of
- **WHEN** a client asks for `server/status` without `activity`
- **THEN** the reply has no host figures and no mount points

### Requirement: The host's figures are decoded as untrusted
The host's figures and mount points SHALL be additive to the protocol, and the client SHALL treat a CPU count, CPU share or memory figure that is missing, malformed or out of range, and an available memory above the total, as not reported.

#### Scenario: A hostile host block
- **WHEN** a reply's host block claims more available memory than total, or a CPU share above all of its CPUs
- **THEN** the client shows no memory figure, or no CPU share, and keeps the rest

### Requirement: The Host view shows the host's figures as meters
The live dock, expanded for a connected host, SHALL show, under a row naming the host and its connection state, a CPU meter (share of all CPUs, with the CPU count), a Memory meter (used of total) and one Disk meter per distinct filesystem its workspaces are on (used of total; named by mount point when there are several), then a summary row naming the server's terminal and process counts that opens the Host list. The Host list SHALL show the same host row and meters above the server's row. A figure the server does not report SHALL have no meter row.

#### Scenario: The host at a glance
- **WHEN** the dock is expanded for a connected host with one workspace
- **THEN** it lists the host with `connected`, then CPU, Memory and Disk rows each with a bar and its figure, then the summary row

#### Scenario: Two filesystems
- **WHEN** the host's workspaces are on `/` and on `/data`
- **THEN** the dock and the Host list show `Disk /` and `Disk /data`, each with its own used and total space

### Requirement: A meter's colour says how close to full it is
A Host view meter SHALL be filled in one flat colour: green in the normal case, yellow when it is getting high, red when it is critical. CPU SHALL be high from three fifths busy and critical from nine tenths; memory high with under a quarter available and critical with under a tenth; a disk high with under a fifth free and critical under the low-disk rule.

#### Scenario: An idle host
- **WHEN** the host is 8 % busy with half its memory in use
- **THEN** the CPU and Memory meters are green

#### Scenario: Memory running out
- **WHEN** the host reports less than a tenth of its memory available
- **THEN** the Memory meter is red

#### Scenario: A disk filling up
- **WHEN** a workspace's filesystem has 77 GB free of 935 GB
- **THEN** its Disk meter is yellow, and red once it is under the low-disk rule

### Requirement: A Host view row's figures are never cut off
Every Host view row's CPU share and memory SHALL be drawn right-aligned at the row's right edge in fixed columns and SHALL NOT be truncated in favour of the row's label; the label SHALL be truncated instead. A push SHALL repaint only the rows whose text or meter changed.

#### Scenario: A narrow sidebar
- **WHEN** the sidebar is too narrow for a terminal row's label and its figures
- **THEN** the label ends in an ellipsis and the CPU share and memory are shown whole

#### Scenario: One figure moves
- **WHEN** a push changes only one terminal's CPU share
- **THEN** that terminal's row, its group's totals and no other row are repainted
