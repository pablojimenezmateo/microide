
## Purpose

Define how the client reaches a host (one ssh ControlMaster, interactive auth in a terminal), starts or installs `microide-server`, and tracks and recovers the connection.

## Requirements

### Requirement: One ssh master per host and one channel per project, over stock sshd
The client SHALL establish one ssh ControlMaster per `(user, host, port)` with `BatchMode=yes` and reach the server through one channel per open project. It SHALL require no inbound port, no port forwarding, no `sshd_config` change and no root on the host. Host and user strings SHALL be validated against `[A-Za-z0-9._-]`, SHALL NOT start with `-`, and SHALL follow `--` in every ssh argv. The control path SHALL fit the 108-byte AF_UNIX limit.

#### Scenario: A host string that looks like an option is refused
- **WHEN** the user enters `-oProxyCommand=evil` as a host
- **THEN** it is rejected before any process is spawned

#### Scenario: A MaxSessions 1 host works
- **WHEN** the host's sshd allows one session per connection and the user opens three host terminals and runs a build
- **THEN** everything runs over the one channel with no second connection or authentication

### Requirement: Authentication happens in a terminal tab
When the batch connection fails for want of a credential or an unknown host key, the client SHALL open a terminal tab running the same ssh command without `BatchMode` and wait for the control socket to appear. No password field SHALL exist and no credential SHALL be stored.

#### Scenario: A passphrase-protected key
- **WHEN** the user's key needs a passphrase
- **THEN** a terminal tab prompts for it, and the connection proceeds once the user answers there

### Requirement: Attach-or-start, then install when missing or mismatched
The client SHALL run `remote.server_command`, else `~/.local/share/microide/server/microide-server`, else `microide-server` on `PATH`, with `attach`. If the command is not found or the handshake reports an incompatible protocol, and `remote.server_install` is not `off`, the client SHALL copy the matching static server into `~/.local/share/microide/server/` over the existing connection using the single fixed install script (directory passed as `$0`, created 0700, binary 0700, written to a temporary name then renamed) and retry. With install off it SHALL show the copy command instead. A mismatch with live terminals SHALL install beside the running server and ask before restarting it. A compatible server OLDER than the client's release SHALL keep serving (with its terminals) while the client installs its own release beside it and offers a restart; a server that is newer, or whose release cannot be ordered, SHALL be left alone, so an older client never downgrades a host.

#### Scenario: First connect to a host with no server
- **WHEN** the host has no `microide-server` anywhere
- **THEN** the client installs it, shows an Installing progress row throughout, and reaches Ready without any action from the user

### Requirement: Connection states are visible and recoverable
The client SHALL track Disconnected, Connecting, NeedsAuth, StartingServer, Installing, Ready, Reconnecting and Offline. A dead link SHALL move Ready to Reconnecting, which SHALL attach with resume. A status-bar segment SHALL show a host glyph, the host and the state, in a tone that matches the state, and `Remote: Show Status` SHALL show the details. A down link (Offline, or Disconnected after a failure) SHALL show the `HostDisconnected` banner across the editor column with Reconnect and Copy ssh command, and SHALL NOT also post a notification, open a panel tab or print the error on the welcome page. NeedsAuth SHALL make the segment actionable: clicking it SHALL focus the ssh sign-in terminal tab. Installing and StartingServer progress SHALL show in the segment. The banner and segment state SHALL clear when the state does. No state SHALL animate.

#### Scenario: A laptop wakes on a new network
- **WHEN** the link is declared dead and connectivity returns
- **THEN** the client reconnects, every host terminal resumes from its offset, the segment returns from `reconnecting` to the host name alone, and no banner remains

#### Scenario: Connection refused
- **WHEN** opening a remote project fails with connection refused
- **THEN** the segment reads the host with `disconnected` in the error tone, the banner offers Reconnect and Copy ssh command, and no toast or panel tab reports the same failure

### Requirement: The host entry points sit beside their local twins
The remote verbs SHALL live in a top-level `Remote` menu between Git and Terminal: Open Folder on Host…, Show Status, Show Changed on Host, Show Host Server Log, Forward a Port…, Stop Forwarding a Port…, Reconnect, Disconnect, Stop Host Server and Remove Mirror…, with their menu labels carrying no `Remote:` prefix while their command-palette labels keep it. The File menu SHALL NOT also list Open Folder on Host…. The cold-start welcome page SHALL offer Open Folder on Host… as a second start button under Open Folder…, in its own layout slot. The Terminal menu keeps New Local Terminal, available in a remote project. An item whose action is not available (no host connected) SHALL be shown dimmed rather than hidden. The status bar's remote segment SHALL open the Remote menu as a popup anchored at the segment when clicked, in place of any single command. In Compact mode the Remote menu SHALL be in the hamburger popup like every other top-level menu, and when the bar overflows it SHALL be in the chevron's popup in order, never dropped. A terminal tab's title SHALL say where it runs: a host terminal's title names the host, a local terminal in a remote project is prefixed `local · `, and the interactive-auth tab is prefixed `ssh · `.

#### Scenario: A user who has not read the README
- **WHEN** the editor starts with no project
- **THEN** the welcome page and the Remote menu both show how to open a folder on a host

#### Scenario: The welcome buttons never collide
- **WHEN** the welcome layout is computed for the no-project page at any size
- **THEN** the host-folder button lies below the open-folder button and above the recent rows, and clicking it opens the host prompt

#### Scenario: Everything remote is in one place
- **WHEN** a remote project is connected and the user opens the Remote menu
- **THEN** every remote verb that needs no typed argument is listed, labelled without the `Remote:` prefix, and the same verbs are found in the palette by typing `remote`

#### Scenario: The host's segment is the shortcut
- **WHEN** the user clicks the status bar's segment naming the connected host
- **THEN** the Remote menu opens as a popup above the segment, and Escape closes it

#### Scenario: Nothing to act on
- **WHEN** no host is connected and the user opens the Remote menu
- **THEN** Open Folder on Host… is available and the connection verbs are dimmed, not missing

#### Scenario: Host and local terminals are never confused
- **WHEN** a local project and a remote project are both open, each with a terminal, and the remote project also has a local terminal
- **THEN** the remote project's host terminal tab names its host and runs there, its local terminal is prefixed `local · ` and runs here, and the local project's terminal carries neither and runs here

#### Scenario: A local shell from a remote-only window
- **WHEN** the only open project is remote and the user runs `Remote: Open Local Terminal`
- **THEN** a terminal tab opens whose shell runs on this machine

### Requirement: What a project had open follows the user between machines
While `remote.roam_session` is on, a client SHALL leave on the host, for each remote project it has connected, the project's files that are open in editor tabs -- paths relative to the root, each with its caret, and which one was in front -- at once when a session save finds the set of open files changed (which files, their order, which is in front), and, carets included, when its window loses focus, which also saves the session of the remote project in front. A caret that moved SHALL NOT be sent on its own between those: sessions are saved at every pause in typing. It SHALL NOT leave unsaved text, untitled buffers, compare or merge tabs, files outside the project, or the layout. On each new connection a client SHALL ask the host for what was left and, when another machine left it and it is not what this client already has open or was already offered, SHALL raise one row naming that machine with a button that opens those files beside what is open, the one that was in front last and at its caret; nothing open on this client SHALL be closed, moved or replaced. The text SHALL be kept by the server per workspace root in a directory private to the user (`state/put`, `state/get`, capability `state`), bounded in size and with keys of `[a-z0-9-]`; a server without the capability SHALL leave the feature silent. A client SHALL treat what it reads as untrusted: only relative paths that stay under the root are kept, within a bound on their number. The host's terminals need no such record: a connect already brings back the ones no client holds.

#### Scenario: Leaving one laptop for another
- **WHEN** a project has three files open on one machine, its window loses focus, and another machine connects to the same project
- **THEN** the second machine shows one row saying three files were open on the first, and its button opens them, the one that was in front last and at its caret, leaving the second machine's own tabs as they were

#### Scenario: Typing costs the link nothing
- **WHEN** the user edits a file of a remote project for an hour without opening or closing a tab or leaving the window
- **THEN** nothing about the session is sent to the host in that hour

#### Scenario: A machine is not offered its own
- **WHEN** a machine reconnects and the host holds what that same machine left
- **THEN** no row is raised

### Requirement: A review follows the user between machines
While `remote.roam_session` is on, a client SHALL leave on the host, for each remote project it has connected, the review targets of the repository at the project's root -- reviewed files and hunks and notes, each note with when it was sent and a line comment with its lines, with every path relative to the repository and without the client's own root -- when its window loses focus after any of them changed, and on a connect when what it holds differs from what the host holds. A mark or a note SHALL NOT be sent when it is made. On each new connection a client SHALL ask the host for what was left and merge it without asking, one target (base and head) at a time: a target it does not hold is added, and one it holds is replaced when the host's copy was changed later. Clearing a review SHALL leave its target empty with the time of the clear, so that the clear is the newer copy and the marks do not return from a machine that still holds them. The text is untrusted: a path that leaves the repository, a malformed entry or a list past the review state's caps SHALL be dropped, and text that is not the format SHALL change nothing. Past 384 KiB the least recently changed targets SHALL be left out whole.

#### Scenario: A review begun at work goes on at home
- **WHEN** the user marks files reviewed and notes a hunk on one machine, leaves its window, and connects to the project from another
- **THEN** the second machine shows those marks and that note on the same review, with nothing asked

#### Scenario: Marking costs the link nothing
- **WHEN** the user marks forty hunks reviewed without leaving the window
- **THEN** nothing about the review is sent to the host until the window loses focus

#### Scenario: A cleared review stays cleared
- **WHEN** a review is cleared on one machine and another machine that still holds its marks connects later
- **THEN** that machine's marks for the review are gone, and they are not sent back

#### Scenario: An older host server
- **WHEN** the host's server does not list the `state` capability
- **THEN** nothing is left, nothing is offered, and no error is shown

### Requirement: A port that starts listening is decided once
A port on the host SHALL be considered for automatic forwarding when a program starts listening on it after the connection, under `remote.auto_forward_ports` and `remote.auto_forward_ports_source`. A listener SHALL be told apart by its sockets, not only by its port number. A program that replaces a listener that was already there at connect, on the same port, SHALL be considered once, under the same rule as a port that starts listening. A port already considered SHALL NOT be considered again while it keeps listening: a forwarded port keeps its forward through its listener's restarts, without a new announcement, and a port the rule or the user decided against is not offered again. A port SHALL be the project's if the project's terminal printed it, whichever came first, the listen or the print: a listening port no project printed SHALL wait for its banner, and be decided once when a project's terminal prints it, until it stops listening. A banner SHALL count while it is among the last 200 lines of one of the project's terminals. The server SHALL report listeners only when the set of listening sockets changes; a server that reports no sockets SHALL be handled by port number, as before.

#### Scenario: A dev server that listens first and prints its address after
- **WHEN** a program started outside the project's process tree listens on port 5173, the host reports it, and only then the project's terminal prints `localhost:5173`
- **THEN** port 5173 is forwarded as the project's, once

#### Scenario: A dev server that was running before the connection restarts
- **WHEN** a dev server listens on port 3000 before the user connects, and after connecting it restarts on port 3000 from the project's terminal, printing `localhost:3000`
- **THEN** port 3000 is forwarded as the project's, once

#### Scenario: A forwarded dev server restarts on every save
- **WHEN** a forwarded dev server restarts on its port again and again
- **THEN** its forward stays and nothing is announced for the restarts

### Requirement: Every host server log line carries its local time
Each line the host server writes to `server.log` SHALL start with the host's local date and time to the second in a sortable form, `2026-12-14 22:31:05`, then a space and the message. It SHALL cost one clock read and one local-time conversion per line, with no new dependency.

#### Scenario: Reading when a connection closed
- **WHEN** the user opens Show Host Server Log after a link dropped
- **THEN** the line saying the connection closed starts with the local time it was written
