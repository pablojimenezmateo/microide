## Purpose

Define the user-visible contract of a remote project: what its local mirror equals and when, how saves reach the host, what host changes do under open tabs, conflicts, link loss and offline saves, held deletes, reopening and removing a mirror, and the remote state the control channel reports.

## Requirements

### Requirement: The mirror is the host's content set
Opening `[user@]host[:port]:/path` SHALL open a local mirror of the host directory's content set (tracked and untracked non-ignored files, one repository deep plus checked-out submodules) as the project root. Once the sync reports Ready the mirror SHALL be byte-for-byte equal to the host's content set, and a change the host makes afterwards SHALL reach the mirror within one round trip plus the 250 ms coalesce window plus the pull of its bytes. The sync's progress SHALL be a sticky notification row keyed by the mirror root that is withdrawn at Ready.

#### Scenario: First open of a repository
- **WHEN** the user opens a 4,500-file repository on a host ~55 ms away with no mirror yet
- **THEN** the project tab and sidebar appear at once, the row counts down the files to fetch, and when it is withdrawn one SHA-256 over every file of the content set is equal on both sides

#### Scenario: A host process writes a file
- **WHEN** a process on the host rewrites a tracked file (truncate-in-place or temp-and-rename)
- **THEN** the mirror's copy holds the new bytes within about half a second on that link, without any action in the editor

#### Scenario: A host process writes a tracked file the host ignores
- **WHEN** a process on the host rewrites a file git tracks though the host's `.gitignore` matches it (a force-added fixture or config)
- **THEN** the mirror's copy holds the new bytes as it would for any other tracked file: git's ignore rules do not apply to a file git tracks, so the host server's file watch reports its events, at no cost while it does not change

#### Scenario: A host process writes a tracked file under a directory the watch skips
- **WHEN** a process on the host rewrites a file git tracks under a directory the file watch leaves out (`build/`, `out/`, `node_modules/`, a directory `.gitignore` excludes), however many such files the project tracks
- **THEN** the mirror's copy holds the new bytes as it would for any other tracked file: the host server watches a skipped directory while it holds tracked files and reports only their events, with no periodic scan and no limit on their number

### Requirement: A save lands locally and is pushed under compare-and-swap
A save in a remote project SHALL write the mirror first and return, then push the bytes to the host with the mirror's recorded base hash as the precondition. The push SHALL never overwrite a host version the mirror had not seen. While the project is disconnected (deliberately or by a dead link) a save SHALL still succeed locally, be journaled, and be replayed in order on the next Ready.

#### Scenario: Save on a connected project
- **WHEN** the user edits a clean file and saves
- **THEN** the tab is clean at once and the host file holds the bytes within two round trips

#### Scenario: Save a new file the host ignores
- **WHEN** the user makes a file the host's `.gitignore` matches, and the project later reconnects
- **THEN** the host holds the file and the mirror keeps its copy, though no listing of the content set names it

#### Scenario: Save while disconnected
- **WHEN** the user runs `remote-disconnect`, edits a file and saves, then `remote-reconnect`
- **THEN** the save succeeds locally with the tab clean, and the host file holds the bytes within two round trips of the reconnect

#### Scenario: Save during a dead link
- **WHEN** the ssh master is killed and the user saves before the client has reconnected
- **THEN** the host segment reads reconnecting, the client reconnects by itself, and the host file holds the save afterwards; a link back on the first attempt shows no banner and posts no row

#### Scenario: Save while the link stays down
- **WHEN** the ssh master is killed, the host stays unreachable while the user saves, and then becomes reachable again
- **THEN** the `HostDisconnected` banner shows across the editor column, the save waits queued in the mirror, and the banner's Reconnect lands it on the host and takes the banner down

### Requirement: A host change under an open tab follows the editor's external-change contract
When the mirror pulls a new version of a file that is open and CLEAN, the buffer SHALL reload silently and the change SHALL be counted into the aggregated "N files changed on host" notification. When the file is open and DIRTY, the buffer SHALL be kept, a `save` SHALL be refused naming the banner, and the editor's changed-on-disk banner SHALL offer Compare (the host's version beside the unsaved buffer in a compare tab), Reload (take the host's) and Keep my edits (keep the buffer, so the next save pushes it). Only a file that is open and dirty notifies individually; everything else is aggregated.

#### Scenario: Host edit under a clean tab
- **WHEN** the host prepends a line to a file open in a clean tab
- **THEN** the buffer shows the line without a prompt, "1 file changed on <host>" is posted, and a later save keeps both the host's line and the user's

#### Scenario: Host edit under a dirty tab, user keeps theirs
- **WHEN** the host changes a file the user has unsaved edits in and the user saves
- **THEN** the save is refused with a message naming the banner, Compare opens `<file> (on disk) ↔ <file> (your changes)`, and Keep my edits followed by a save pushes the buffer so the host holds the user's version and the tab is clean

#### Scenario: The host edit arrives while a save is on its way
- **WHEN** the user saves, and the host's change to the same file reaches the mirror after the save was checked and before it is written
- **THEN** the save writes nothing, the banner shows, the buffer keeps the edit unsaved, and the host keeps its version

#### Scenario: Host edit under a dirty tab, user takes the host's
- **WHEN** the same conflict is answered with Reload
- **THEN** the buffer holds the host's version, the tab is clean, and the next save pushes normally

### Requirement: A pushed version the host changed meanwhile is a parked conflict
When a journaled or in-flight push finds the host's version differs from the base (the host changed the file while the save was unsent), the push SHALL be parked, the mirror SHALL keep the user's bytes, and a sticky conflict row per file SHALL offer Keep Mine, Take Host's and Merge (a three-way merge editor from the common base). `remote-resolve <path> <mine|host|compare|merge>` SHALL be the command form of those buttons. A parked conflict SHALL survive a restart of the editor.

#### Scenario: Offline save meets a host edit
- **WHEN** the user saves while disconnected, the host changes the same file, and the client reconnects
- **THEN** `<file> changed on <host> and here` is posted with Keep Mine, Take Host's and Merge, and the host file is unchanged until one is chosen

### Requirement: A mass delete is held unless the host moved HEAD
A watch delta or manifest that would delete more than `remote.mass_delete_threshold` of the mirror SHALL be held, the tree untouched, with a prompt naming the count that offers Apply and Disconnect. A branch switch on the host (`watch/moved`) SHALL apply its deletes without the prompt. The count SHALL be taken over the removals this machine applied for the host in the last 10 seconds together with the new ones, because one removal on the host reaches the watch in several deltas, each under the threshold alone: a delta that takes that total over the threshold SHALL hold its own removals and put the ones of those 10 seconds back, held with it. The 10 seconds are this machine's, measured from when it applied a removal; the host does not say which of its deltas belong to one change, and a repository move is the only change it names. So when the rest of one removal reaches this machine more than 10 seconds after a part under the threshold was applied, that part SHALL stay removed and only the rest is held.

#### Scenario: Checkout of an old branch
- **WHEN** the host checks out a commit that removes a third of the tree
- **THEN** the mirror follows within seconds with no prompt

#### Scenario: A removal that arrives in parts
- **WHEN** the host removes 140 of 150 files with no HEAD move and the watch reports 15 of them, then 125
- **THEN** the 15 are put back and all 140 are held when the second delta is applied within 10 seconds of the first, and when it is applied later than that the 15 stay removed and 125 are held

#### Scenario: A host directory vanishes
- **WHEN** the host's tree loses most of its files with no HEAD move (an unmounted disk)
- **THEN** the mirror keeps its files and the prompt offers Apply and Disconnect

### Requirement: Changed on Host lists what the host changed
The Changes panel SHALL show, for a remote project, a Changed on Host section listing the files the host changed since the user last cleared it, each comparable against the version the mirror held before, and `remote-clear-changes` SHALL empty it. `remote-changes` and the "N files changed on host" row's Show button SHALL open Changes with that section selected.

#### Scenario: Agents rewrite files while the user works
- **WHEN** host processes change 40 files over a minute
- **THEN** one row reports the count (replaced in place as it grows), Show opens Changes at the Changed on Host section with the 40 paths, and opening one compares the before and after

### Requirement: The mirror keeps the versions the host replaced
The mirror SHALL record, per path, each content the host replaced or deleted after the first sync, newest first with the time it was replaced, bounded to 16 versions per path and 2,000 paths, and SHALL persist that index with the mirror (`meta/history`) so it survives Clear, a reconnect and a restart. The index SHALL name versions only: their bytes are the object store's, and a version whose bytes the store no longer holds SHALL NOT be offered. `Remote: File History…` (`remote-file-history [version]`) SHALL list the active file's versions as a pick, and a chosen version SHALL open read-only against the file as it is now, or alone when the host deleted the file. The index SHALL be decoded as untrusted: a truncated or forged file yields the records before the damage.

#### Scenario: An agent rewrites a file three times
- **WHEN** the host replaces a mirrored file's content three times
- **THEN** File History lists the three earlier contents newest first, and opening the oldest compares it against the file as it is now

#### Scenario: The list outlives Changed on Host
- **WHEN** the user clears Changed on Host, or quits and reopens the project
- **THEN** File History still lists the versions the mirror recorded

#### Scenario: A version whose bytes are gone
- **WHEN** the object store's budget has removed a version's bytes
- **THEN** that version is not listed

### Requirement: Reopening the mirror reconnects it
The mirror tree SHALL carry a record of its host and host root beside it, and opening that tree from the recents list, a restored session or the command line SHALL reconnect it as the remote project rather than open it as a local folder. Only the mirror's own tree in its own data directory SHALL be recognized; a copy or a moved directory is a local folder.

#### Scenario: Restart of the editor
- **WHEN** the editor is relaunched on the mirror path with the same data directory
- **THEN** it connects, "Connected to <host>:<path>" is posted, and a save pushes within two round trips

### Requirement: One window holds a mirror at a time

Only one microide window SHALL have a remote project open at a time. A second window that opens it, by `remote-open`, from recents, by its mirror's path or from a restored session, SHALL be refused with a message saying that the project is open in another microide window, and SHALL write nothing in the mirror. The hold SHALL end when the first window closes the project or the window, and when its process dies. Closing a project and opening it again in the same window SHALL NOT be refused, and SHALL keep what had not reached the host.

#### Scenario: Two windows on one remote project
- **GIVEN** a remote project open in one window
- **WHEN** a second window opens it
- **THEN** the second window is refused with "it is open in another microide window", and the first window's mirror is untouched

#### Scenario: The first window lets go
- **WHEN** the first window closes the project, closes, or crashes
- **THEN** the second window can open the project

#### Scenario: Closed and reopened at once
- **GIVEN** a remote project with an offline save
- **WHEN** the user closes it and opens it again in the same window straight away
- **THEN** it opens, and the save reaches the host once connected

#### Scenario: Closed before the host confirmed a save
- **GIVEN** a save that the host has written, though the project closed before its answer arrived
- **WHEN** the file is saved again and the project is opened
- **THEN** the newer save reaches the host, and the file is not a conflict

#### Scenario: Removing a mirror another window has open
- **WHEN** a window runs Remove Mirror… on a project that another window has open
- **THEN** the notification refuses, saying it is open in another microide window, and nothing is deleted

### Requirement: The window does not wait for a mirror

The editor SHALL NOT read, decode, walk or save a mirror on the thread that draws
the window. Opening or switching to a remote project SHALL return before the
mirror's saved table is loaded; the table SHALL be loaded in the background, and
until then the project SHALL NOT sync and a file opened in it SHALL wait for the
table instead of being judged against an empty one. Closing a tab, switching
projects, and closing or reopening a remote project SHALL NOT wait for a save of
the table. Quitting SHALL wait for the last saves for 2 seconds at most, all
mirrors together, a call to a silent host included, and SHALL NOT wait for an ssh
connection to open or end; a save not done by then is one cut short by
a crash, and an edit it did not record SHALL still reach the host. A state
file that cannot be read SHALL be reported as the project's sync error and SHALL
be left on disk unchanged: the editor SHALL NOT sync, pull, push or save over it.

#### Scenario: Switching to a restored remote project with a big mirror
- **GIVEN** the editor restarted with a local project active and a remote project of 120,000 files in another tab
- **WHEN** the user switches to the remote project's tab
- **THEN** the tab is shown without waiting for the mirror's table
- **AND** the status shows the mirror's files once the table has loaded in the background

#### Scenario: A disk that holds the table's save
- **GIVEN** a remote project whose table save does not finish
- **WHEN** the user closes the project, opens it again and quits
- **THEN** closing and reopening return at once, and the quit goes on after 2 seconds
- **AND** the edits are found and sent when the project is next open and connected

#### Scenario: The mirror's state file is damaged
- **GIVEN** a mirror whose state file cannot be decoded
- **WHEN** its project is opened
- **THEN** the project opens and reports that the mirror's state is unreadable
- **AND** nothing is pulled into the mirror, pushed to the host or written over the state file

### Requirement: The mirror's table is saved by what changed
A save of the mirror's table SHALL write in proportion to the entries that changed since the last save, not to the size of the mirror, and a sync that changed no entry SHALL write nothing. A save cut short by a crash or a power cut SHALL lose at most that save: the table SHALL reopen as it was after the save before it.

#### Scenario: One file changes on the host of a big mirror
- **GIVEN** a synced mirror of 120,000 files
- **WHEN** one file changes on the host and is pulled
- **THEN** the table's save records that one entry and leaves the rest of the state file untouched

#### Scenario: A reconnect that finds nothing new
- **WHEN** the mirror reconnects and its sync finds every entry as it was
- **THEN** the table is not written

### Requirement: A mirror's tree is walked once per load
Loading a mirror's table SHALL walk its tree once, both to remove the write temporaries whose writer is gone and to find the files no entry records; the syncs that follow SHALL NOT walk the tree again, whether they succeed or fail. A file found that way SHALL reach the host at the first sync that succeeds.

#### Scenario: A host that cannot be reached
- **GIVEN** a mirror holding a file that landed on disk before its journal recorded it
- **WHEN** the project is opened and its syncs fail because the host cannot be reached
- **THEN** no sync walks the mirror's tree
- **AND** the file reaches the host at the first sync that succeeds

### Requirement: Host processes run on the host
Terminals, language servers, debug adapters, formatters, plugin tools and git of a remote project SHALL run on the host through the project's launcher, with host paths translated at the transport, and SHALL take no more host round trips than the same scenario takes processes locally.

#### Scenario: Terminal
- **WHEN** the user opens a terminal in a remote project and runs `hostname`
- **THEN** the host's name is printed

#### Scenario: Go to definition
- **WHEN** clangd runs on the host and the user asks for the definition of a function defined in the same file
- **THEN** the caret lands on the definition; cross-file navigation follows the host's `compile_commands.json`, and its absence is reported by the plugin, not silently

### Requirement: A mirror can be removed from the editor
`Remote: Remove Mirror…` (`remote-remove-mirror <root> [discard]`) SHALL delete a closed remote project's mirror — its tree, objects, journal and state — and its recents entry, and SHALL NOT remove a mirror that holds anything the host does not unless `discard` is given, naming the count and one path when it refuses: a push journaled and unsent, a conflict, a tracked file whose bytes no longer match its base though nothing journaled it (a crash between the write and the journal, a tool writing into the tree while the project was closed), a file in the tree the mirror's state does not know, or a path the host ignores that exists only in the mirror. A mirror whose state cannot be read SHALL be refused the same way, never counted as empty. An open project's mirror SHALL be refused with "close the project first": closing the project is what runs the dirty prompt for its tabs. Run bare from the Remote menu or the palette, the command SHALL offer a pick of the closed remote projects whose mirror is on disk, each named `host:/path`; from the command line or the control channel a bare command SHALL reject with its usage. The menu row SHALL be dimmed while the recents list names no remote project that is not open. The window SHALL NOT wait on the disk for a removal: reading the mirror's state, counting what it holds and deleting it SHALL run off the window's thread, the outcome SHALL be told in a notification, the mirror SHALL NOT be opened until the removal has ended, and a removal cut short by a crash SHALL leave either the whole mirror or none of it in place.

#### Scenario: Removing a closed project's mirror from the menu
- **WHEN** a remote project has been closed and the user runs Remote > Remove Mirror…
- **THEN** a pick lists that project as `host:/path`, and choosing it deletes the mirror directory and drops the project from the recents list

#### Scenario: Removing the active project's mirror
- **WHEN** `remote-remove-mirror <root>` names the mirror of a project that is still open, with one dirty tab
- **THEN** it is refused with "close the project first" and nothing is deleted; closing the project runs the dirty prompt, after which Remove Mirror… offers it

#### Scenario: Unsent pushes
- **WHEN** the closed project has a journaled save the host has not received
- **THEN** the command's notification refuses, naming the count, and the mirror is removed only when the command is run again with `discard`

#### Scenario: A big mirror
- **WHEN** the mirror of a closed project with 120,000 files is removed
- **THEN** the command returns at once, the window keeps painting while the mirror is read and deleted, and a notification says when it is gone

### Requirement: The control channel reports remote state
The `status` query SHALL carry, for a remote active project, `remote: {host, hostRoot, state, filesPending, bytesPending, unsentPushes, conflicts}` with `state` one of the lifecycle's connection states plus `syncing` and `ready`, and the `projects` query SHALL mark each remote project with its `host` and `hostRoot`. A driver SHALL be able to wait for `state == "ready"` instead of reading a notification's text.

#### Scenario: A driver waits for the sync
- **WHEN** a client polls `status` after `remote-open`
- **THEN** it sees `connecting`, `starting`, `syncing` with a falling `filesPending`, then `ready`, and `unsentPushes` rises by one on an offline save and falls to zero after the reconnect
