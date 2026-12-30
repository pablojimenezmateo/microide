
## Purpose

Define host terminals: a pty and terminal model on the host, screen-state frames to the client, semantic input, predicted echo, scrollback and multi-client sharing.
## Requirements
### Requirement: The pty and the terminal model live on the host
`term/open {cwd, shell, rows, cols}` SHALL create a pty on the host owned by the server and run the shell in it, with the terminal model parsing its output on the host. `term/resize` SHALL resize it; `term/colors` SHALL give it the client's terminal colours (foreground, background and the sixteen palette colours), sent on attach and on every change, from which the host SHALL answer OSC 4, 10 and 11 and report a switch between dark and light; a cell's palette entry SHALL cross the wire as the entry, for the client to colour; `term/close` SHALL shut it down — unless another client is attached, when it SHALL detach only the closing client (closing a tab on one machine does not end a shell someone is using on another). A dropped link SHALL NOT signal the shell or anything it runs.

#### Scenario: A build in a host terminal survives a lid close
- **WHEN** a host terminal is running a long command and the client machine suspends for ten minutes
- **THEN** the command is still running on resume and its output since the suspension is shown after reattach

### Requirement: The wire carries screen state and scrollback lines, not the byte stream
The host SHALL send `term/screen` deltas of the visible screen, coalesced to at most one per 16 ms (33 ms while the handle's credit window is more than half full), plus completed scrollback lines as `term/lines` under the per-handle credit window. Each `term/screen` SHALL carry `echo_ack` and the capture bits the client needs locally (mouse capture, motion capture, focus events, cursor shape and visibility).

#### Scenario: A loud build costs the link only visible change
- **WHEN** a command in a host terminal writes 10 MB/s of output
- **THEN** the wire carries screen deltas and credit-windowed lines, never the raw output, and the client's frame time is unaffected

### Requirement: Input is semantic and encoded on the host
`term/input` SHALL carry key presses (keysym plus modifiers), pastes (text) and mouse events (button, action, cell) as semantic events, each with a monotonically increasing `input_seq`. The host SHALL encode them using its own current mode state (cursor-key mode, Kitty keyboard flags, bracketed paste, mouse tracking and encoding, size).

#### Scenario: An arrow key pressed as vim exits reaches the shell correctly
- **WHEN** the user presses an arrow key in the same instant a full-screen program leaves application-cursor mode
- **THEN** the byte sequence written to the pty is the one for the mode the host is in when it encodes the key, not the client's one-round-trip-old view

### Requirement: The terminal's outward signals reach the client
`term/event` SHALL carry the window title, the bell, OSC 7 working-directory reports (as host paths, mapped by the client), OSC 52 clipboard writes, and the terminal's OSC 7501 program status table. A clipboard write SHALL be applied by the client under the same policy a local terminal uses. The program status table SHALL be sent whole, to each client only when it changed since what that client was last sent, and to a client on attach; the client SHALL validate every record and refuse a frame that carries an invalid one.

#### Scenario: A program sets the tab title
- **WHEN** a program in a host terminal sets the title with OSC 0
- **THEN** the client's terminal tab shows that title

#### Scenario: A host agent blocks
- **WHEN** a program in a host terminal reports `state=blocked` with OSC 7501
- **THEN** the client's Agents view lists it as a remote agent that needs the user, and an unchanged table is not sent again

### Requirement: A host program's editor is the client's
The server SHALL give its shells an `EDITOR` that hands the file a program runs it on to the client attached to that terminal: `term/edit {handle, path, line, text}` from the helper, delivered as one frame's `edit` to the client that typed last among those whose wire version carries it, and left unanswered until that client's `term/edit-done {token, text?}`. The client SHALL open the text in an editor tab on a private copy named as the file is, and SHALL send what is saved there when the last view of the copy closes; the helper SHALL then write the host file in place only when the text differs, and exit 0. A save alone SHALL NOT release the program. The request SHALL survive a dropped link: it is handed again, under its token, to the next connection that attaches the terminal, and a client that already has it open ignores the repeat and answers on its next connect; it SHALL end with a failing helper when that client leaves the terminal deliberately (`term/detach`, `term/close`), and SHALL be withdrawn when the helper exits. Whatever the forwarder cannot serve -- no capable client attached, more than one file, an option it does not know, a file that is not UTF-8 text of at most 1 MiB -- SHALL run the terminal's own editor with the same arguments. The server SHALL set `EDITOR` only, so a shell profile's `EDITOR` or `VISUAL` wins.

#### Scenario: A commit message is written in a tab
- **WHEN** `git commit` runs in a host terminal with a client attached
- **THEN** `COMMIT_EDITMSG` opens in an editor tab on the client, `git` waits, and closing the tab after a save completes the commit with that message

#### Scenario: An older client is attached
- **WHEN** the only attached client speaks wire version 4
- **THEN** it is sent no edit and the program gets the terminal's own editor in its pane

#### Scenario: The laptop lid closes mid-edit
- **WHEN** the link drops while the tab is open, the tab is closed offline, and the client reconnects
- **THEN** the program receives the saved text then and goes on

#### Scenario: The project is closed mid-edit
- **WHEN** the client that holds the edit closes the project or quits
- **THEN** the helper exits non-zero, the host file is unchanged and nothing on the host waits for a tab nobody has

### Requirement: Echo is predicted locally and validated by echo_ack
`TerminalPredictionOverlay` SHALL be a pure value type over the rendered lines, the typed events with their `input_seq`, the confirmed screens with their `echo_ack`, and the RTT estimate. It SHALL predict a printable character at the cursor and a backspace, draw pending predictions underlined, confirm a prediction when a frame with `echo_ack >= seq` shows the predicted cell, and drop a contradicted prediction and stop predicting until a confirmed frame agrees again. It SHALL predict nothing for control keys, at the right margin, while the cursor is hidden, or on the alternate screen until the program has shown it echoes. `remote.predict` SHALL be `adaptive` (predict only while the RTT estimate exceeds 30 ms) by default, with `always` and `never`. The host SHALL set `echo_ack` to the latest input written to the pty once the pty has produced output since that write, or after 50 ms otherwise.

#### Scenario: A typed glyph appears in the keystroke's frame
- **WHEN** the RTT estimate is 120 ms and the user types `a` at a shell prompt
- **THEN** `a` is painted, underlined, in the frame that handles the keystroke, and the confirmed frame replaces it with no visible change

#### Scenario: A wrong prediction is gone within a round trip
- **WHEN** the user types a character the program does not echo (a password prompt)
- **THEN** the predicted glyph disappears when the next frame with a covering `echo_ack` arrives, and no further predictions are drawn until a confirmed frame agrees

#### Scenario: A mode change during a burst leaves the confirmed screen exact
- **WHEN** the host enters the alternate screen between two predicted keystrokes
- **THEN** the screen after the next confirmed frame equals that frame byte for byte, with no leftover predicted cells

### Requirement: The host holds the authoritative scrollback and attach resumes from an offset
Each host terminal SHALL keep its scrollback on the host, sized by `terminal.scrollback_lines`. Attach SHALL deliver the visible screen plus `remote.scrollback_prefetch_lines` (default 500) immediately and older history lazily through `term/scrollback`, keyed by the trim-total offset, with nothing duplicated. Lines that pass the scrollback limit before a frame carries them SHALL be dropped as a local terminal drops them: no row and no rule, and the client SHALL drop the older lines it holds with them; a client asks for this with `drops_past_scrollback` in `term/open` and `term/attach`, so no protocol change is needed. Lines the credit window held back while the host still holds them SHALL be one dim rule, `⋯ N lines not received yet ⋯`, that loads them when it is scrolled into view, also when the client's scrollback is full, within that limit. When the host answers that it no longer holds them, the rule SHALL read `⋯ N lines lost: output outran the connection ⋯` and SHALL NOT be asked for again. A shell that exited while detached SHALL keep its final output and exit status until a client has seen them.

#### Scenario: Reattach from a different machine shows history
- **WHEN** a client with no local scrollback attaches to a terminal with 5,000 lines of history
- **THEN** the screen and the last 500 lines paint within two round trips, and scrolling up fetches older pages without blocking the shell thread

#### Scenario: Clearing the scrollback on the host clears the client's
- **WHEN** `clear` ends with `CSI 3 J` in a host terminal
- **THEN** the next frame tells the client to drop the history it holds, and scrolling up shows nothing from before it

#### Scenario: A burst longer than the scrollback lands in one frame
- **WHEN** `seq 1 5000` runs in a host terminal with 2,000 lines of scrollback and lands within one frame tick
- **THEN** the terminal shows the last 2,000 lines and the screen with no rule, as a local terminal does

#### Scenario: Lines held back by the credit window load when scrolled to
- **WHEN** the credit window held back lines the host still holds, and the client's scrollback is full
- **THEN** a `not received yet` rule stands in for them, and scrolling it into view replaces it with the lines

#### Scenario: A newer client meets an older server
- **WHEN** a client that sends `drops_past_scrollback` attaches to a server that does not know it
- **THEN** the server ignores the field and sends the lines past the scrollback as a held-back run; the client shows its rule, and after the host answers it has none, the rule reads lost

#### Scenario: An older client meets a newer server
- **WHEN** a client that does not send `drops_past_scrollback` attaches to a newer server
- **THEN** the server sends held-back runs as before and never the dropped run, so the older client decodes every frame

#### Scenario: Reattach with a partial buffer duplicates nothing
- **WHEN** a client that already holds lines up to offset N reattaches
- **THEN** it receives lines from N onward only

### Requirement: Two clients share one pty at the size of the one typing
When two or more clients are attached to one terminal, the pty SHALL take the size of the attached client that most recently sent input, and SHALL change to another client's size when that client sends input. While no attached client has sent input, the pty SHALL take the smaller of their sizes in each dimension. A client whose pane is larger than the pty SHALL draw the unused margin as such; one whose pane is smaller SHALL show the last rows and first columns that fit. Attaching and resizing SHALL NOT by themselves take the size from the client that typed last.

#### Scenario: A second client with a smaller window, before anyone types
- **WHEN** a second client attaches with fewer columns than the first and neither has typed
- **THEN** the pty is resized to the smaller width and both clients see the same output

#### Scenario: A machine left attached does not hold the one in use
- **WHEN** a small client stays attached and idle while the user types in a larger client
- **THEN** the pty takes the larger client's size, and the idle client mirrors a screen larger than its pane

#### Scenario: The size follows the keyboard
- **WHEN** the user then types in the small client
- **THEN** the pty is resized to the small client's pane before that input reaches the program

### Requirement: A host terminal requested before the connection is ready waits for it
A terminal requested in a remote project while that project's connection is not `Ready` SHALL be created at once as a pending pane in the terminal strip, showing the connection's state as one status line in its body, rewritten only when that state changes. The pane SHALL NOT be dropped, and input to it SHALL be dropped rather than queued. When the connection first reaches `Ready`, every pending pane of that connection in the active project SHALL start its shell (or reattach, per "Reopening reattaches each terminal to its host shell") in its recorded directory; a pending pane of an inactive project SHALL start when that project is next activated with its connection `Ready`. If the connection fails for good (`Disconnected`, `Offline`), the pending panes SHALL show that and relaunch with Enter, as an exited pane does. This applies to the project's default terminal, to revived terminals and to terminals the user opens from the `+`, the menu or the palette. A pane that starts or reattaches SHALL give the host its current size, the size its pane was laid out at while it waited, and a start SHALL NOT reset that size to a default. A pane is laid out whenever the panel shows a different terminal, even one at the same tab index with the same number of panes as the one shown before.

#### Scenario: A remote project opens with its terminal
- **WHEN** a remote project is opened and its link takes three seconds to become `Ready`
- **THEN** the terminal panel shows one terminal tab from the moment the project opens, reading as connecting, and a shell prompt from the host appears in that same tab once the link is `Ready`, with no tab added or removed

#### Scenario: The host terminal opens at its pane's size
- **WHEN** a remote project opens in a 1440x900 window, after a local project showed its own first terminal in the same panel, and the remote terminal's pane holds 6 rows of 138 columns
- **THEN** `stty size` in that terminal prints `6 138` as soon as the shell runs, with no window or pane resize in between

#### Scenario: A terminal opened while connecting is not lost
- **WHEN** the user clicks `+` while the remote project's link is still connecting
- **THEN** a second pending tab appears immediately and becomes a host shell when the link is `Ready`

### Requirement: Host terminals survive quitting microide and closing the project
Quitting microide and closing a remote project's tab SHALL leave every running host terminal of that window or project running on the host: the client SHALL stop receiving its frames without sending `term/close`. In both cases this SHALL be one explicit detach step — over the closing project's terminals before its state is persisted and torn down, and over every open project's terminals (active or not) before quit persists — not a consequence of the order of unrelated calls or of how the process exits, so the test binaries, which run destructors at quit, behave as the shipping binary does. Closing a terminal tab or pane, or the shell exiting, SHALL still end the host terminal per "The pty and the terminal model live on the host". Only a terminal whose shell is still running SHALL be left on the host: one whose shell has already exited while this client was attached SHALL be closed by quit and by close-project, so that no process-less buffer is left holding the server open, and its tab SHALL revive as a fresh shell. When `terminal.restore_sessions` is off, quit and close-project SHALL close every host terminal instead, so a user who opted out of revival leaves nothing running.

#### Scenario: Quit leaves the host shell running
- **WHEN** a remote project's terminal is running `watch date`, a second remote project that is not the active tab also has a terminal, and the user quits microide
- **THEN** both shells are still running on the host afterwards, and the server lists both terminals as attached to no client

#### Scenario: Closing the project leaves the host shell running
- **WHEN** the user closes the remote project's tab instead of quitting
- **THEN** the server still lists the terminal, attached to no client, and the shell and `watch` keep running

#### Scenario: Closing the tab still ends the shell
- **WHEN** the user closes that terminal tab instead
- **THEN** the host shell and `watch` are ended, and the server no longer lists the terminal

#### Scenario: Exited shells leave nothing behind
- **WHEN** the user ends each of three host shells with Ctrl+D, leaves their tabs open, and quits microide
- **THEN** the server lists no terminal, and an on-demand server with no other workspace idles out

#### Scenario: Opted out of revival
- **WHEN** `terminal.restore_sessions` is off and the user quits, or closes the project, with a host terminal open
- **THEN** the host terminal is closed, as closing its tab would

#### Scenario: A close is still queued when the client ends
- **WHEN** a terminal tab was closed and the user disconnects, closes the project or quits before the link has carried its `term/close`
- **THEN** the client sends what it had queued before it drops the link, and gives up once the link carried nothing for 500 ms or after 5 s in all; a quit gives up no later than its own 2 s budget, the one the mirror saves share, so a quit never waits longer for a slow link than for a slow disk

#### Scenario: The ssh command still holds the close when the link is dropped
- **WHEN** the client has handed everything it had queued to its ssh command and drops the link, and the command has not delivered it to the host yet
- **THEN** the client waits for the command to end under the same deadline the send had (5 s in all from the start of the end, at a quit the quit's own deadline), and only then ends the command; a client whose send gave up, or whose link was already down, ends its command at once

#### Scenario: The close never arrived
- **WHEN** the link carried nothing until the client gave up
- **THEN** the terminal stays on the host with no client, and the next connect of its project reopens it in a tab and says so in the connect's row ("1 terminal left running with no tab, reopened")

### Requirement: Reopening reattaches each terminal to its host shell
The project session SHALL record, for each host pane, the server epoch and the host terminal handle, in addition to the layout, directory and command it records today. On reopen, each such pane SHALL be pending, showing the connection's pending line, until its connection is `Ready` and the one `server/status` reply of that connect (below) has listed the server's terminals; its fate SHALL then be decided once, from that listing:
- the server's epoch equals the recorded one and the handle is listed: the pane SHALL cold-attach to it, showing the live screen plus `remote.scrollback_prefetch_lines` of history with a dim `reattached` rule beneath it, and older history fetched on scroll;
- the epoch is the same and the handle is not listed: the terminal was closed since this machine's last session (from another machine, or here before a crash kept the record), so the client SHALL NOT start a shell and SHALL remove the pane, and its tab when it was the tab's last pane;
- the epoch differs and the server lists at least one terminal, exited or not, under the project's root other than one this project's own panes already hold: the server restarted and the project has newer terminals, so the client SHALL NOT start a shell and SHALL remove the pane the same way, the listed terminals being adopted as below;
- the epoch differs and the server lists no such terminal: the pane SHALL start a fresh shell in the recorded directory.

After the reply is applied — panes kept, started or removed, and the unclaimed terminals adopted (below) — the panel's content, visibility and keyboard focus SHALL be what they were before it whenever at least one terminal tab remains, the active terminal tab being the recorded active one if it survived, else its nearest survivor, else the first adopted; only when no terminal remains SHALL the panel end as closing the last tab by hand leaves it. Removing a pane SHALL NOT hide and re-show the panel.

The per-host row (below) SHALL say how many terminals were reattached, how many started fresh and why (the host server restarted, with the host's session-survival policy named when it explains the loss), and how many of this machine's last session were not reopened and why (closed since this machine's last session, or the host server restarted and the project has newer terminals). A listing the client could not decode whole (a row it dropped as malformed, or more rows than it reads) SHALL prove nothing about a handle it does not show: that pane SHALL attach. With no listing — the status request failed, or an older server's reply has none — the epoch known from the connection's hello SHALL decide alone: the same epoch attaches, another starts fresh and is counted as started fresh because the host server restarted. A terminal listed but gone by the time its attach arrives SHALL fall back to a fresh shell in the recorded directory, and is not counted again. A pane with no recorded host terminal (its shell had exited and was closed at quit, or it was opened while connecting) SHALL start at `Ready` when no recorded pane of its project waits, and otherwise SHALL wait for the same reply and start with the recorded ones, so the project's own new terminal is never the listing's evidence of newer ones. A link that dropped and came back SHALL NOT remove a pane: its terminals reattach on their own, and one the host no longer has ends with the line saying Enter starts a new shell. A recorded terminal whose shell exited while detached SHALL reattach showing its final output and exit line, and SHALL relaunch with Enter. A session written without these records SHALL revive fresh shells as before. The session SHALL also record, for each host pane whose tab had no unseen output, a fingerprint of the screen it last showed. A background tab SHALL be marked as having unseen output only when the host screen differs from the one last seen: a reattach, after a link drop or a restart, that shows the recorded screen again SHALL NOT mark it, and output the host produced while the client was away SHALL, also when the screen reads the same but lines scrolled into the host's scrollback meanwhile. The fingerprint SHALL be taken when the session is saved and around a reattach's first frame, never per output chunk.

#### Scenario: watch date comes back
- **WHEN** the user runs `watch date` in a remote project's terminal, quits microide, waits a minute and reopens it
- **THEN** the same tab, once the link is `Ready`, shows `watch` still updating with the current time, and scrolling up shows the lines printed before the quit

#### Scenario: Quiet background terminals stay quiet across a restart
- **WHEN** two host terminals print nothing while microide is closed, and it reopens with one of them not shown
- **THEN** the terminal not shown carries no unseen-output mark

#### Scenario: A background terminal that printed while microide was closed
- **WHEN** an agent in a host terminal printed while microide was closed, and its tab is not shown on reopen
- **THEN** that tab is marked as having unseen output

#### Scenario: The host server restarted in between
- **WHEN** the host server was stopped and started again between the quit and the reopen
- **THEN** the tab starts a fresh shell in the recorded directory, and the host's row says one terminal started fresh because the host server restarted

#### Scenario: A build finished while microide was closed
- **WHEN** a host terminal's build finished and its shell exited while microide was closed
- **THEN** on reopen the tab shows the build's last output and the exit line, and Enter starts a new shell in the same directory

#### Scenario: Terminals closed from another machine stay closed
- **WHEN** this machine's last session recorded four host terminals of a project, another machine closed them and works in two terminals of its own, and this machine reopens the project
- **THEN** it starts no shell, ends with exactly the other machine's two terminals, and the host's row says four terminals were not reopened because they were closed since this machine's last session

#### Scenario: The host server restarted and the project has newer terminals
- **WHEN** the host server restarted after this machine's last session, and another machine has since opened terminals in the project, running or exited
- **THEN** this machine starts no shell for its recorded terminals, adopts the newer ones, and the host's row says its terminals were not reopened because the host server restarted and the project has newer terminals

#### Scenario: The connection is up before the recorded terminals are restored
- **WHEN** a project's recorded host terminals are restored and its connection is already established, because the connection finished first or the project's terminals are restored after it connected
- **THEN** each recorded pane is still pending and asks the host for nothing until the `server/status` reply is applied; a pane whose terminal is not listed starts no shell

#### Scenario: The host server restarted and nobody else did anything
- **WHEN** this machine's last session recorded three host terminals and one tab whose shell had exited, and the host server restarted before the reopen
- **THEN** all four tabs start fresh shells, and the host's row says three started fresh because the host server restarted

#### Scenario: Every recorded terminal is stale and others are adopted
- **WHEN** the panel shows the terminals while reconnecting, every recorded terminal was closed since this machine's last session, and the host has two the project left with no tab
- **THEN** the panel still shows the terminals, now the two adopted ones, with keyboard focus where it was

#### Scenario: A split keeps its live pane
- **WHEN** a recorded tab was split and only one of its two terminals is still listed
- **THEN** the tab comes back with that one pane, reattached

#### Scenario: An older server
- **WHEN** the host server's status reply carries no terminal listing
- **THEN** a pane recorded under the same epoch attaches as before, and one recorded under another starts fresh

### Requirement: Host terminals nobody is attached to are discoverable
The `server/status` reply SHALL list the server's live terminals — handle, the workspace root of the connection that opened it (empty for a terminal-only session), current directory, number of attached clients and whether the shell has exited — bounded by its terminal cap, and its per-workspace terminal count SHALL be derived from that list. When its connection reaches `Ready`, the client SHALL ask once for the server's terminals; that one reply SHALL decide the session's recorded panes (above) first, and then name the terminals under the project's root that no pane claims and no other client is attached to. With `terminal.restore_sessions` on, the client SHALL adopt each such terminal into a new last terminal tab of that project — active or not — cold (its screen and history), without changing the active terminal tab, the panel's visibility or keyboard focus, so a session that ended without recording its terminals (a crash, a kill) or another machine's window that detached loses nothing and asks nothing. With `terminal.restore_sessions` off they SHALL be offered instead. The report SHALL be one row per host that sums the connect — terminals reattached, started fresh (with the reason), reopened from no tab, and (opted out) running with no tab — the last with **Attach** (open each unclaimed one in a new terminal tab, cold) and **Close** (end them) actions, each an `ActionId` taking the host and the handles so the palette, the control channel and later surfaces reach them. `Remote: Show Status` SHALL list the unclaimed terminals. The client SHALL decode the listing as untrusted, a missing or malformed field reading as not reported; an older server whose reply has no listing SHALL be treated as having nothing to list, and the protocol version SHALL NOT change.

#### Scenario: A terminal left by a crash is reopened
- **WHEN** microide crashed while a host terminal was open, so the session never recorded its handle, and the user reopens the project
- **THEN** the terminal is back in a new tab with its screen and history, without a button to press, and the host's row reports one terminal left running with no tab, reopened

#### Scenario: An unclaimed terminal of a background project
- **WHEN** the project whose connection lists an unclaimed terminal is not the active one
- **THEN** the terminal is adopted into that project's tabs, not the active project's

#### Scenario: Opted out of revival, a crash's terminal is offered
- **WHEN** `terminal.restore_sessions` is off and a crash left a host terminal running
- **THEN** the host's row reports one terminal running with no tab, and Attach opens it in a new tab with its screen and history

#### Scenario: A terminal another machine is using is not offered
- **WHEN** a second machine is attached to a host terminal of the same project
- **THEN** that terminal is neither adopted nor reported as unclaimed

#### Scenario: An older server
- **WHEN** the host runs a server whose `server/status` reply carries no terminal listing
- **THEN** the row reports the reattaches alone and nothing is listed as unclaimed


### Requirement: An outage is shown once, at its end, and a long one stops typing
A host terminal whose link drops SHALL be detached only once the link has been down for the detach grace (2 s), measured from when the client noticed the drop, with one timed wake at that moment and no polling. Before the grace ends nothing changes: the tab keeps its label, and keys and pastes are held and sent on return as before. From the grace's end the tab SHALL read `<label> · detached`, keys and pastes SHALL be dropped rather than queued, the ones held since the drop SHALL be dropped at return, and the first dropped key of the outage SHALL post one status-bar notice, *"Typing is off in <tab> until <host> is back"*. No line SHALL be written when the link drops. When a detached terminal's link returns, one line SHALL be written: *"[<host> was unreachable for <duration>: <cause>]"*, the duration counted from the last answer the client had from the host (any frame, a ping's answer included), not from when the drop was noticed, the cause being *it stopped answering* (missed pings), *the connection closed* (the transport ended) or *you disconnected*, followed by *"; what you typed meanwhile was not sent"* when typing was dropped, the duration as `42 s`, `3 min 10 s` or `2 h 5 min`. When the terminal does not come back, the outage's line SHALL come first and the existing line saying the shell ended after it. A terminal that fails to open SHALL still say so at once. Local terminals SHALL be unaffected, and there SHALL be no setting.

#### Scenario: A blip
- **WHEN** the link drops and returns within the grace while the user types
- **THEN** the tab never reads detached, what was typed runs on return, and no line is written

#### Scenario: A long outage
- **WHEN** the link stops answering for a minute while the user keeps typing
- **THEN** the tab reads detached from the grace's end, one notice says typing is off, nothing typed during the outage is sent, and on return one line says the host was unreachable for 1 min, that it stopped answering, and that what was typed was not sent

#### Scenario: The host's first frame on return rewrites the view's rows
- **WHEN** a detached terminal's link returns and the host's first frame replaces the view's rows: the whole screen for a view that had none or whose frame did not fit, or a screen that starts above the point the view resumed from
- **THEN** the outage's line is written once that frame is applied, above the screen, with the duration counted to the link's return, and a link lost again before any frame arrived is the same outage with one line

#### Scenario: The screen takes rows back from the scrollback
- **WHEN** a later frame's screen starts above the previous one, as after the view grows taller
- **THEN** a line the client wrote itself (the outage's line, the reattach mark) stays, directly above the screen, and only the host's rows move into the screen

#### Scenario: The host sends its whole screen again later
- **WHEN** a frame that replaces every row of the view arrives after the client wrote lines of its own into the scrollback (an earlier outage's line, the reattach mark), on the primary screen or while a full-screen program runs
- **THEN** those lines stay, in their order, directly above the rows the host sent, and a rule standing for host lines not received is dropped with the rows it stood for

#### Scenario: The whole screen sent again says anew which lines are not received
- **WHEN** the scrollback held a rule for host lines not received yet, and a frame that replaces every row of the view arrives
- **THEN** the old rule SHALL go with the host rows around it, because that frame describes the host's scrollback again from its first line: a line still withheld comes as a rule of that frame, so one rule stands and not two, and a line it carries is shown itself

#### Scenario: The terminal is gone on return
- **WHEN** a detached terminal's server restarted while the link was down
- **THEN** the outage's line comes first, then the line saying the shell ended and Enter starts a new one

#### Scenario: Enter while detached starts nothing
- **WHEN** a host terminal is detached and the user presses Enter in it, or chooses Relaunch Terminal
- **THEN** Enter is dropped like any other key, Relaunch is unavailable because its host is unreachable, and when the link returns the tab holds the same shell; only a shell that ended is replaced by a new one

#### Scenario: A shell that ended says Enter starts a new one
- **WHEN** a terminal's shell exits (a local shell, which Enter relaunches in the same directory)
- **THEN** its last line reads `[process exited · Enter starts a new shell]`; a terminal that ran a command instead of a shell, such as a task, keeps the plain `[process exited]`
