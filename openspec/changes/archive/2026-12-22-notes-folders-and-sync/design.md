# Design

## Context

See `proposal.md` for the motivation. What shapes the approach:

- Notes are plain `<name>.md` files; the file's bytes are exactly the note's text
  (`notes` spec). This must stay true on every machine and on the hub.
- A project's notes folder is `projects/<ProjectStateDirectoryName(root)>`, a name
  plus a hash of the local path. It is different on every machine.
- The remote-project stack already exists and is hardened by a fault matrix
  (`tools/qa/remote.py`). Read from the code, `MirrorSyncEngine` already has:
  pushes under compare-and-swap against a per-file base, a durable journal for
  offline saves, journaled local creates/renames/deletes (`NotifyLocalTreeOps`),
  local-only entries, conflict records that carry `renamed_from`, base and host
  copies for a merge (`FetchMergeSides`), held mass deletes, and kept versions
  (`FileVersionHistory`). `RemoteProject` is a kernel type built from a `Config`
  with no shell dependency. The server's `WorkspaceTree::ContentSet` walks a folder
  that is not a git repository.
- `src/compare/MergeModel` is a kernel three-way merge.
- One server per user serves many roots (`remote-server-daemon`), and client and
  server ship together (wire changes are allowed).
- Repo rules that bind this work: nothing on the shell thread, thin shell (the
  members file is at its cap), services behind narrow boundaries, zero idle cost,
  persisted records through the structured format, every decoder treated as
  untrusted input.

Settled by the spike in task group 1 (results under D2, D4 and D9): what the engine
does on its first sync over a local tree that already holds files; whether its
store's metadata folder can live inside the mirrored tree; whether the server's
traversal filter lists a hidden folder (`.reminders` must sync, `.sync` must not).

## Goals / Non-Goals

**Goals:**

- No path through sync unlinks or overwrites user text without a copy the user can
  reach (trash, version history or a conflict copy).
- One sync engine in the tree, not two.
- A machine that is offline for a week needs no special handling when it returns.
- Sync off costs nothing; sync on costs one link and one push per written note.

**Non-Goals:**

- Stable identities for notes (Joplin-style IDs). Paths are the identity.
- Merging at finer grain than lines, or any CRDT.
- A hub that is anything but an ssh host running the microide server.
- A copy of deleted notes on the hub. Copies live on the machines (trash, history).
- Real-time co-editing of one note from two machines.

## Decisions

### D1. Local-first through one hub, plain files everywhere

Every machine and the hub hold the same tree of plain files. Sync is driven by the
clients; the hub applies conditional writes and reports changes.

*Alternatives.* **Joplin's format** (ID-named items with a metadata footer, a local
database): Joplin needs IDs and lock files because its targets cannot do atomic
conditional writes. Ours can, and IDs would end "the file is the note".
**git over ssh**: history and merging for free and no server needed, but no change
notifications, attachments bloat history, an interrupted merge leaves the folder in
a state the app must repair, and every sync is several subprocesses. **A
`notes.folder` setting** pointed at a third-party synced folder: conflicts and
history become that tool's, and reminders cannot travel.

### D2. One engine: `MirrorSyncEngine` with a notes policy

The notes root is a second mirrored root driven by the existing engine. The
differences from a remote project become an explicit policy object passed in
`Options`, not forks of the code:

| Behaviour | Remote project | Notes |
|---|---|---|
| First sync over existing local files | host is the content set | union: push local-only, pull hub-only, keep both on a difference |
| Both sides changed | park, ask (Keep Mine / Take Host's / Merge) | merge with `MergeModel`; on overlap write a conflict copy, take the hub's |
| Hub deleted a file | unlink in the mirror | move to the desktop trash |
| Local delete of a file the hub changed | conflict | drop the delete, pull |
| Mass delete threshold | 100 rows and 25 % | 20 rows and 25 %, both directions |
| Damaged or missing table | damaged: report, sync nothing | first link; a damaged table is set aside under a dated name and reported once |

*Why not a second engine.* The risk in sync is in the failure cases (kill mid-push,
reconnect mid-pull, crash between journal and write). The engine already passes a
fault matrix for those; a new engine would have to earn that again.

*Why a spike first.* The engine's contract today is "the mirror equals the host".
If union-on-first-link or trash-on-pull cannot be expressed as policy without
touching the core state machine, the fallback is a `NotesSyncEngine` that reuses the
transport (`RemoteWorkspace`: manifest, watch, conditional write, tree ops) and the
store types but owns its own reconciliation. The specs do not change either way.

*Decision (after the spike).* Policy on `MirrorSyncEngine`, at these seams only:

- The conflict seam (a two-sided change, a "different" file on first link, a local
  delete the hub refused because its copy changed) is resolved at once on the
  engine's queue with `FetchMergeSides` + `MergeModel`, then `ResolveConflict` or a
  conflict copy plus take-the-hub's, instead of being parked.
- A disposer for pulled deletes (the set-aside branch of `DeleteNow`) moves the file
  to the desktop trash.
- Thresholds through `Options`.
- The store layout and the sweep (D4) and the hub traversal (D3).

`ReconcileRow`, `ReconcileListedFile` and `ReconcileDelete` stay untouched. If phase 2
needs a change inside them, that is a design change to raise before making it.

*Spike result (task 1.1).* Run against the real server over a non-git host folder
with a local tree that already held files, and no saved table:

- The first sync is already a union. `SweepTree` records every unrecorded local file,
  `AdoptUntrackedLocalFiles` (run once, before the first sync) marks each one
  push-pending, and the manifest's rows are pulled where the local file is missing.
  Local-only files were pushed, hub-only files pulled, equal files agreed, and
  nothing was deleted on either side, at the root and in subfolders. 30 local files
  against an empty hub: all pushed, no hold. A tree whose `meta` was removed relinked
  over an equal hub with no transfer and no conflict.
- The one difference from the notes contract: a path present on both sides with
  different bytes is parked as a conflict (local bytes kept, hub unchanged), where
  notes want "kept twice".
- A hub delete is applied as a set-aside into `meta/recently-deleted`, kept 10 s
  (`kSameCheckout`) and then removed: an unlink, as expected.
- A damaged table is not a first link today: the engine reports it and syncs nothing
  (`MirrorSyncEngine/WithAnUnreadableStateSyncsNothingAndKeepsIt`). Task 5.2's
  "damaged `.sync` means first link" is a notes-policy change, not current behaviour.
- A local delete whose hub copy changed comes back from `DeleteTreeNow` as a parked
  conflict, the same seam as a two-sided edit.

*As built (group 5).* The policy is `MirrorSyncEngine::Options::policy`; with it
empty a remote project behaves as before. `ReconcileRow`, `ReconcileListedFile` and
`ReconcileDelete` are unchanged. The seams:

- *Settle.* Any entry put in conflict (`PutEntry`) schedules one coalesced
  `SettleConflicts` on the engine's queue. It reads the base from the object store,
  the local file and the hub's current copy, and asks `settle_conflict` for a
  `Settlement`: `TakeHost`, `KeepLocal`, `Merged` (written locally against the bytes
  it read, then pushed against the hub's hash) or `KeepBoth` (the local bytes as a new
  conflict copy, then the hub's text written against the bytes it read). A push that
  loses the race repeats the merge, three times at most, then waits for the next sync.
  Edit beats delete is the policy's answer when one side is missing.
- *Trash.* A pulled delete is set aside as before (precondition checked on the
  open file), then moved to the desktop trash with its original path in the
  `.trashinfo`. The set-aside record keeps the trash path, so the mass-delete window
  still counts it and a hold that trips takes it back out of the trash. A trash
  failure puts the file back, keeps its row (retried at the next sync) and is
  reported once in `Status::trash_error`.
- *Renames.* `follow_host_renames`: before a manifest or a watch delta is reconciled,
  a path the hub dropped and a path it added with the same content hash, each the
  only one with that hash, are a rename: the local file moves, with any unpushed edit,
  and its agreed version follows it. A local rename refused because the hub's copy
  changed is now kept with its agreed version (`TreeOpNow` no longer drops it), and
  settling it renames on the hub first, against the hub's hash, then merges. A push
  refused because the note is gone from the hub checks the hub's listing for a rename
  before keeping the note.
- *Mass-delete line.* Held when the removals are at least the row minimum and more
  than the fraction (it was "more than the minimum"). A remote project passes 101,
  so its line stays where it was (more than 100 rows and more than the fraction);
  notes pass 20.
- *Damaged table.* `unreadable_state_relinks`: the state, its backup, the state log
  and the journal move to `.sync/damaged-<date>-<time>/`, reported once in
  `Status::state_set_aside`, and the machine links again.
- *Hub paths.* A row or delete naming the store's metadata folder inside the tree
  (`.sync`) is dropped and counted in `Status::refused_host_paths`. Absolute and
  escaping paths were already refused by the manifest decoder, which refuses the
  whole manifest: nothing syncs while the hub sends one, and the error stays in the
  status until it stops.

*A second client (Android, decided).* The phone reuses the C++ kernel through a
native bridge: `MirrorSyncEngine` with `NotesSyncOptions`, `NotesSyncPolicy`,
`MirrorStore`, `RemoteWorkspace`, `RemoteConnection`, `RemoteServerClient` and the
protocol. It reaches the host with an embedded ssh library, not the `ssh` binary,
keeps a full local copy and syncs in the background. The wire carries nothing
desktop-specific: the hello names the root (`named_root: "notes"`), the reply carries
`{name, path, machine_id}`, paths are relative, hashes are BLAKE3, and the
hub's traversal is the server's. `.sync` is one client's private state, never on the
wire. Nothing from the store down spawns a process.

Where the kernel assumes a spawned `ssh` (to be replaced by a caller-provided byte
stream when the phone client starts, not before):

- `RemoteHostSession` is the only owner of ssh. Through `platform::LocalProcessLauncher`
  it starts the ssh master (`ControlPath`), probes the host (`uname -m`), uploads the
  server binary on ssh's stdin, starts and queries the daemon with remote commands
  (`RemoteArgv`), and connects with `RemoteServerClient::ConnectCommand` over an
  `ssh … attach` argv. A phone needs a `RemoteHostSession` whose connect step takes a
  stream it is given instead of this sequence; whether the phone also uploads the
  server binary, or finds one a desktop installed, is open.
- `RemoteServerClient` already has the seam: `ConnectFds(read_fd, write_fd, hello)`
  runs the same framed protocol over any pair of descriptors (a socketpair fed by the
  ssh library would do). `ConnectCommand` is the only spawning entry.
- Desktop facts the policy uses that a phone answers differently: the desktop trash
  (`platform::MovePathToTrashAs`, the XDG trash; the phone sets
  `trash_pulled_deletes` false or gets its own disposer) and the machine id
  (`/etc/machine-id`; unreadable on a phone, so "this machine is the hub" never
  matches, which is right).

### D3. The hub is the host's own notes folder, served as a named root

The client asks the server for the root `notes` by name; the server resolves it to
`<its data dir>/microide/notes`, the hub machine's own notes folder, creates it if
missing, and serves it as a workspace. A client never sends a host path for it.

Any program on the host is a first-class writer there: an agent writing a daily
briefing, an editor, or a microide running on that machine. The engine already
treats host-side edits as its normal case (watch delta, pull, merge on a two-sided
change), so such a write reaches every linked machine within the remote mirror's
existing bound while it is connected, and at its next connection otherwise. A
removal there is a pulled delete: trash on the machines, and the mass-delete hold.

A file there that the server cannot read (an outside writer's permissions, a read
error) is listed as `ManifestEntryKind::Unreadable`, with its size, mode and time and
no hash (protocol 8, which this change introduces). Dropping it would read as a
removal: the machines would trash their copy and the reminder sweep would delete its
reminder. The engine keeps such a path's entry and copy as last listed, plans no pull,
delete or move for it, counts it in `unreadable`, and remembers the paths it has no
entry for in memory only (cleared by each full listing and by a new engine), so
`StateOf` answers `HostUnreadable` and `HubLists` says listed. A push to it is refused
by the server's precondition read and is blocked as any refused write, so it is tried
once per sync asked.

*History.* The first version of this decision served a separate
`<data dir>/microide/notes-hub` and treated a desktop on the hub machine as an
ordinary client, so that every writer went through compare-and-swap. It was reversed when the user asked for an agent on
the server to write notes there (a daily briefing) and see them on every PC: outside
writers on the hub are now required, so "every writer pushes under compare-and-swap"
no longer holds anyway, and the hub's folder must be the obvious one.

*A microide on the hub machine* uses the folder directly as local notes: no link, no
sync state, no sync status. `notes.sync_host` naming the machine itself is refused.
"Itself" is recognised without guessing from host names: when serving `notes`, the
server reports an identity of the folder, the host's machine id
(`/etc/machine-id`, else `/var/lib/dbus/machine-id`) and the folder's canonical
path; the client compares that pair with its own machine id and the canonical path
of its own notes folder. Equal means the same folder on the same machine, and the
link is refused with "this machine is the hub". A host that cannot report a machine
id is never taken for this machine (accepted: every systemd host has one).

*Traversal (from the spike, D4).* The `notes` root has its own traversal on the
server: every regular file under the root except the `.sync` folder; no default
ignore rules, no `.gitignore`, never git mode whatever appears in the folder, and
symlinks not followed. A project root keeps `ProjectTraversalFilter`. Since the hub's
folder is also the host's own notes, a microide on the hub machine must tolerate a
`.sync` it never writes there (it never lists, searches or pushes dot names anyway).

### D4. Sync state lives in `<notes>/.sync/`

The engine's table, journal, object store and version index go in `<notes>/.sync/`.
Names starting with a dot are already refused for notes and folders, never listed
and never pushed. A backup of the notes folder therefore carries its own sync state
and stays consistent with itself. Losing `.sync/` is safe: the machine is treated as
linking for the first time (union).

*One window at a time.* The link takes `flock(LOCK_EX | LOCK_NB)` on
`<notes>/.sync/lock` (`MirrorLock`) before it starts an engine, writes the hub record or
sets a state aside, and holds it for its life; the kernel drops it on exit or crash, so it
is never stale. Two engines over one table would corrupt the store, and with sync on every
second window would run one. A link refused the lock connects nowhere, starts no engine,
writes nothing under `.sync/` (the engine's start, which clears `incoming/`, runs only
under the lock, so it cannot remove another window's fetch), and reads
`Offline · Another microide window syncs these notes.`. It keeps its descriptor on the lock
file open and watches the file through `OpenFileWatcher`: the holder opened it writable, so
its close raises `IN_CLOSE_WRITE`, and the link tries the lock once per such event (a third
window may win; then it keeps waiting). Once it holds the lock it opens the store as its
start would have, then connects, so a takeover with the hub unreachable still tracks
what waits. Keeping its own descriptor is what keeps the
link from waking itself: a retry that opened and closed the file would raise the event it
waits for. The watch exists only while the link is refused. A remote project's mirror is
not locked yet (TD-479).

*Spike result (task 1.2).* Not as the code stands; three changes are needed, all
small and outside the reconcile logic:

- `MirrorStore(directory, tree_name)` always makes the tree and `meta` siblings under
  `directory`. Putting `meta` at `<notes>/.sync` needs a constructor that takes the
  tree and the metadata folder as two paths.
- The client's `SweepTree` walks the whole tree with no filter, so files under a
  `.sync/` inside it are recorded as unrecorded and pushed: a local `.sync/local-state`
  reached the hub on the first sync. The sweep must skip the metadata folder.
- The server's non-git walk (`WorkspaceTree::ContentSet`) applies
  `ProjectTraversalFilter`: the default rules plus any `.gitignore`. It has no
  dot-name rule, so it lists `.sync` (a hub `.sync/hub-state` was pulled) as well as
  `.reminders`. The hub root needs a traversal of its own that leaves out `.sync`.

The same walk drops the default build folders (`build/`, `builds/`, `bin/`, `obj/`,
`out/`, `dist/`, `target/`, `cmake-build-*/`, `node_modules/`, `.cache/`, `.venv/`,
`.vs/`, `__pycache__/`), honours a `.gitignore` in the hub and switches to
`git ls-files` if the hub folder becomes a repository. For notes this loses text: a
note created in a local folder named `bin` or `dist` was pushed, the hub's next
manifest did not list it, and the client removed it from the local tree as a hub
delete (set aside 10 s, then gone); hub notes under `build/` or `out/` were never
pulled. The `notes` root (D3) therefore lists every regular file except `.sync`,
with no default rules, no `.gitignore` and no git mode. (The same shape affects a
remote project over a non-git root: a file saved under a host-ignored folder is
pushed and then removed from the mirror; the host keeps it. Recorded under "Found
outside this change".)

*Decision.* `MirrorStore` takes the tree and the metadata folder as two paths; the
client's sweep skips the metadata folder; the hub traversal is D3's. A missing or
damaged `.sync` is a first link (a notes policy, D2): a damaged table is set aside
under a dated name, never deleted, and reported once.

*Local removals outside the app (fact for the local mass-delete rule).* Today a
recorded file that vanishes from the local tree outside the app is never pushed as a
delete: the next sync finds it `Missing` in `ReconcileListedFile` and pulls it again
from the hub, both with the engine running and after a restart (spike test:
`a.md` and a whole `dir/` removed by hand came back `Current`; the hub kept both).
The engine has no local watch; it learns of local changes only through
`NotifyLocalWrite` / `NotifyLocalTreeOps` and the sweep at load. One exception at
load: before the first sync after a start, a recorded file that is missing while an
unrecorded file with the same bytes exists is journaled as a rename
(`AdoptUntrackedLocalFiles`, the `gone_by_base` match). So a notes folder emptied by
another program is restored from the hub, not deleted there; the notes rule for
local removals is to be decided on this basis. Deletes the user makes in the app
are journaled tree ops, pushed and never held.

*Decision (local removals).* Keep the engine's behaviour: a synced note removed
outside microide is restored from the hub at the next sync, and a delete reaches the
hub only when it is made in microide (a journaled tree op). There is no mass-delete
hold in the local direction and no new engine behaviour for it; the hold applies to
pulled removals only (`notes-sync`: "A mass delete is held", "A note removed outside
microide comes back").

*Edits made outside the app (checked for "Changes made outside microide are picked
up").* The sweep at load finds only files the table does not record; it does not
look at recorded ones. A recorded file edited outside the app is found by the next
full sync instead: `ReconcileListedFile` calls `MirrorStore::CheckLocal` for every
listed row, which stats the file and hashes it when its size, mtime or ctime differ
from the recorded signature, and pushes it when the hub did not move. Checked with
the spike: an outside edit with the engine running reached the hub at the next
`RequestSync`, and an edit made while the engine was stopped reached it at the first
sync after the restart. So "picked up" means "a full sync runs": at start, on `notes-sync`,
and on the Notes place's watch report when its sweep finds a change; no watch for sync alone.

*New files and renames made outside the app while the engine runs.* A full sync alone
does not find them: the sweep that collects unrecorded files ran at load, and the
adoption (`AdoptUntrackedLocalFiles`) ran only before the first sync. A note written
by another program after the start therefore never reached the hub (the qa-remote
lane's NC: a populated folder linked to a running engine). `notes-sync` and every
connect (so a note written while the hub was unreachable travels at the connect) ask
the engine for `RescanLocalAndSync`: on its queue the store sweeps the tree again for unrecorded
files (`FindUnrecordedFiles`) and the engine adopts them, journaling a rename by the
same `gone_by_base` match, before the full sync. A plain `RequestSync` (a pull, a
reconnect) does not sweep; the remote project's mirror never asks for the rescan.

The Notes place's watch report asks for `RescanLocal` instead: the same sweep, plus each
recorded file's signature checked against the store (the stat the plan would make),
and a full sync only when that finds work here: an unrecorded file, a recorded file
that differs or is gone, or a pending tree operation. A touched but unchanged file has
its new signature recorded. The watch also reports the files a pull writes; when each
report listed the hub, a hub whose listing names content it does not serve was listed
and pulled again on every pulled write, about 500 times a second, for as long as the
place showed, and a truthful hub was listed once more per batch of pulled files. Now a pulled write lists nothing, and the hub's own watch
brings the hub's changes. A report that arrives while a sweeping sync is still to run
(the first sync, or one `notes-sync` or a connect asked) leaves the sweep to that sync.

### D5. Merge rule

`MergeModel` from (base, local, hub). A region changed on one side only takes that
side. A region where both sides only inserted at the same anchor keeps both, hub's
first. Any other two-sided region is an overlap: the whole note takes the hub's
text and the local text is written as the conflict copy. A file that is not valid
UTF-8 text, or whose base is no longer in the object store, is an overlap. The
merged result is written locally and pushed with the hub's hash as precondition, so
a third machine's push in between simply repeats the merge.

Conflict copy name: `<name> (conflict, <machine>, <D Mon>)`, `<machine>` being the
client name the roaming session already uses; `-2`, `-3`… when taken.

### D6. Renames are operations, not delete plus create

A rename or move made in the app is journaled as one tree operation and replayed on
the hub as a conditional rename. A rename that arrives from the hub is recognised in
the delta as a removed path and an added path with the same content hash, and a
local unpushed edit of the old path is carried to the new one before the old one is
removed. A rename made outside the app degrades to the hash match.

### D7. One sync service owns the link

A `NotesSyncService` (in `src/workspace/services`, owned in `ShellGlueCache`, wired
from the bootstrapper like `NoteReminderService`) owns a `RemoteProject`-shaped
bundle for the notes root: session, workspace, store, engine, write gate; no
terminals or process launcher. It is constructed only when `notes.sync_host` is
set. `NotesService` and `NoteReminderService` reach it through one narrow interface:
`NotifyWrite(path)`, `NotifyTreeOps(ops)`, and a status snapshot. The engine's
callbacks come back through the shell's write-continuation queue, as the alarm's do.

The link is made at startup (needed for reminders, D9), reuses the ssh control
master of a remote project on the same host, and reconnects with the existing
backoff. Pushes are debounced 5 s after a note's write and flushed on window focus
loss and on quit (bounded to 2 s).

*As built (group 6).*

- The bundle is `project/remote/NotesSyncLink`, a kernel type: one `RemoteHostSession`
  (`named_root = "notes"`, no `workspace_root`), `RemoteWorkspace`, `MirrorStore`
  (`UserTree{notes, notes/.sync}`), `MirrorSyncEngine` and `MirrorWriteGate`, plus a
  worker thread of its own that connects, opens the engine only once `.sync` exists or
  a link succeeds, runs the jobs the shell thread queues and pushes the debounced
  saves (`PushDebounce`, 5 s trailing). The shell thread takes the link's mutex only
  to queue and to read the status.
- `NotesSyncService` is always constructed and dormant; what exists only while
  `notes.sync_host` is set is the link (session, workspace, store, engine, gate,
  thread). The shell test `NotesSyncShell/WithTheSettingEmptyNothingSyncs` checks that
  no link, no sync state and no status line exist while the setting is empty.
  Changing or clearing the setting retires the old link on the background executor,
  so its bounded flush never runs on the shell thread.
- Writes: the notes root's write gate is routed to the link's gate
  (`RemoteHostService::RouteWrites`; every project's gate is the routing gate,
  remote projects' included). `NotesService` reports tree operations (create folder,
  rename, move, trash, attach, discard) as `TreeOp`s, which the link replays to the
  engine off the shell thread. What waits is one walk inside the engine, over each entry
  `MirrorStore::WaitsToPush` (the predicate its `dirty` tally counts), then the tree
  operations not yet on the hub, read through two plain calls: `UnpushedCount()` and
  `UnpushedPaths()`. The link adds the debounced saves for which `WaitsToPush(path)` is
  false (the debounce set is small). The status line's `waiting` is the count, with no
  path copied, so a first link of thousands of notes refreshes the line cheaply;
  `notes-sync-waiting` reads the list on demand (`WaitingChanges()`) into the command
  picker: a save opens its note; a new folder, a delete or a rename to a non-note opens
  nothing.
- Pulls reach the editor through `ApplyProjectChangeBatch` (clean tabs reload, dirty
  ones get the banner); a pulled delete closes a clean tab and leaves a dirty one
  open; the Notes place is marked stale.
- `Synced with <host> · <time>`: the time is when the service last saw the line turn
  Synced (`NotesSyncService::Refresh`), formatted when the row is built
  (`LocalTimeLabel`: `14:02` today, `20 Dec 14:02` otherwise). It is a time, not an
  age, so nothing ticks to refresh it.
- The status line is a row of the Notes place (`notes:sync`), not a header;
  activating it is `notes-sync` (push what waits, clear a refusal, sync, reconnect).
  The Notes place's own watch report asks the link to sync (`Rescan`: no refusal
  cleared, no reconnect); sync keeps no watch of its own.
- Refusals and set-asides: "this machine is the hub" compares the hub's machine id and
  canonical path with this machine's (the id is a value the caller passes, read on the
  link's worker); the hub a machine linked with is recorded in `.sync/hub` (version,
  machine id, path), and a link to a different hub sets the old state aside
  (`other-hub-<time>`) and says so; a listing with a path outside the folder stops
  the link ("The hub sent a path outside the notes folder.") until `notes-sync`. A hub
  that forges paths only in watch deltas makes the session fail and reconnect in a
  loop, writing nothing.
- Conflict copies are announced once (sticky, `Open Copy`), and the copy's row wants
  attention until opened. A held mass removal is one sticky notice with `Delete Them`
  and `Keep Them`.
- A save the hub refused (`MirrorStore` `blocked`, not counted as waiting) is reported
  by the same publisher as a remote project's (`BlockedSaveNotices`, keys
  `remote.blocked-save.<path>` and `remote.blocked.<notes>`; `Retry` / `Replace on
  Host` are `remote-blocked`, which tries the remote projects and then the notes link),
  and the Synced line adds `N saves refused`. A hub note the hub cannot read
  (`Status::unreadable`) is one notice (`notes-sync:unreadable`, the sentence the
  remote project's status uses) until a full listing reads it. Both notices go when
  their count reaches zero and when sync stops.
- History (6.5): the notes policy's `before_replace` keeps a note's text before a pull,
  a take-remote or a merge replaces it, as `.sync/history/<path>/<ns>.md`, the newest
  16 per note (`project/NoteHistory`). `notes-history` lists them in a picker and opens
  one read-only on the left of a comparison with the note as it is now. A rename or a
  move in the Notes place carries a note's history (`MoveHistory`, in the same worker
  job, after the rename succeeded; onto a name with history of its own it merges, and
  the next kept version trims to 16). A rename made on the hub and followed here does
  not. The jobs live in `workspace/notes/NoteVersions`; the comparison's left side names
  the kept file, and its header offers `Restore as a Copy` (a create-new write of
  `<name> (restored[ N]).md` beside the note) and `Replace With This Version`, which keeps
  the note's current text with `KeepVersion` before writing and reloads its tabs as a pull
  does; both report the write to sync. A replace that cannot keep the current text
  writes nothing.
- The `ui` query reports `notesSync {state, text, waiting, reason}`; `reason` is what
  the `Offline` line leaves out (the session's last error, or the user's Stop Server).
- Environment: the notes root, the machine name and the machine id reach the link as
  values from its caller. The engine's trash (`MovePathToTrashAs`, `ForgetTrashInfo`)
  still finds the desktop trash from the environment itself.
- A delete, rename or move made in the Notes place is announced to the engine before it
  touches the disk (`ExpectChanges`) and settled after its report (`SettleChanges`), so
  a sync running in between does not restore it as removed outside microide. The fault
  matrix and the two-client flow found the race; `MirrorWriteGate::ApplyTreeOps` had the
  same window for remote projects and now uses the same pair.
- The link's session follows the settings it was made from: `NotesSyncService::Apply`
  takes the remote session settings' key (`RemoteHostService::SessionSettingsKey`, the
  settings `SessionConfig` reads) and remakes the link when it changes. Before, a
  `remote.ssh_command` set after the link was made never reached it; at a start with
  `--set` the first override (any setting) made the link with the default `ssh`.
- A failed first connect is retried with the backoff (`retry_failed_connect`, the link's
  session only): the session's `Connect` made one attempt, so a host unreachable at
  start, or a fault during the attempt that follows a relink, left the link Offline
  until `notes-sync`. A remote project keeps its one attempt and the user's Reconnect.
  The link's session waits at most a minute between tries (`max_backoff`, 30 s for a
  remote project), and each try is one batch-mode `ssh -fN`. A failure no try can fix
  (a refused key, a changed host key, a name that does not resolve) keeps trying once a
  minute with its reason in the status line; a host that wants interactive sign-in shows
  "Sign in to …" and each try waits `auth_timeout` (5 min) for the user's own ssh.
- Stop Server holds for the notes link too: the host service tells the sync service
  (`notes_server_stopped`), the link disconnects with the same reason and shows
  `Offline` until Reconnect on that host or `notes-sync`. Before, its session saw the
  link die and started a new server on the host. A relaunch with `notes.sync_host` set
  starts the server again through the link: that is what "sync is on" means, and the
  hold is not persisted.
- One link at a time: a remade link (another host, or the session settings) starts
  only after the one it replaces is gone. `NotesSyncService::Stop` retires the old one
  at once (`Retire`: its session disconnects, it handles no session status), and its
  destructor, on the background executor, flushes what waits within `quit_budget`,
  disconnects, flushes the engine (local work only by then) and drops it, then marks its
  `Departure` before the session's teardown (which can wait on an ssh attempt). The new
  link's worker waits on that mark (`Config::after_previous`, woken by the mark or its
  stop) before it opens the store and connects, showing `Syncing` meanwhile; the wait is
  the background executor's backlog plus at most `quit_budget`. Before, a retired link kept retrying, and could sync, with its
  old settings until the executor reached it, and its engine's last flush could land
  after the new engine loaded the same `.sync` store.
  The old link releases the notes lock (D4) before it marks its `Departure`, so the new
  link takes it at once and is never refused by its own predecessor. The departure is
  kept across sync turned off (`NotesSyncService::previous_gone_`), so turning sync off
  and on again waits for the old link too; before, only a direct remake did, and the new
  link could load the store while the old engine flushed.
- The Notes place lists its folders once when a sync settles, not per pulled batch.
  While the status line reads `Syncing…`, a watch report and a pulled batch
  (`MarkListingStale`) only set `listing_owed_`; the rows already shown stay. The sync
  service's existing `changed` hook refreshes the place, and the first `Rows()` after
  the line leaves `Syncing…` (Synced, Offline or Stopped alike) pays what is owed with one
  `Rescan`. A note the user makes or renames in the place shows at once: those paths
  edit the listing themselves and list nothing. Measured on a first link of 5,000 notes
  with the place shown (three runs each): folder listings 92-100 before, 1 after;
  task-pool CPU 1.17-1.26 s before, 0.03-0.08 s after. The cost is that a long pull
  shows its notes when it ends; the status line says `Syncing…` the whole time.

*Protocol 8 hello, as settled.* The request is `{protocol, min_protocol, release, root,
named_root?, settings}`: `named_root` (at most `kMaxRootNameBytes`) names a served root
instead of `root`, never both. The reply adds `named_root: {name, path, machine_id}`
when one was asked for: `path` is the folder's canonical path on the host, and
`machine_id` at most 64 bytes and empty when the host has none. The rest of both messages is unchanged
from protocol 7.

### D8. Folders: paths replace `Scope`

`notes::Scope {General, Project(key)}` is replaced by a folder path relative to the
notes root (empty for the root). `ListScope` becomes a one-level listing of a folder
returning folders and notes; a collapsed folder is never read. The Notes place
builds tree rows from the listings of the expanded folders only. The filter's
content search walks the whole tree off the shell thread, as it does today for the
other projects' folders.

No folder is special, `General` included.
The Quick Note is `notes.md` at the root. Per-project state keeps the set of
expanded folder paths (replacing the two collapsed-section flags).

### D9. Reminders: one file per reminder under `.reminders/`

*Spike result (task 1.2).* `.reminders` syncs both ways today: the server lists it
and the client adopts and pushes it. The only rule to keep it so is that the hub
root's traversal (D4) must not grow a blanket dot-name exclusion.

`.reminders/<note path>` holds one structured record: due, repeat, unseen, and the
wall-clock time of the last change. `NoteReminderService` keeps its in-memory table
and its one alarm; only its store changes (`save` writes or removes one file,
`Restore` lists the folder once at startup). Because `.reminders/` is inside the
synced tree, a set, snooze, ring or acknowledgement is a file write or delete that
sync carries. A pull that changes a reminder file calls back into the service,
which re-arms the alarm and closes or opens the toast.

Two machines that both ring write the same bytes (due 0 or the next occurrence), so
there is nothing to merge. Where two machines changed one reminder differently, the
record with the later change time wins; this is the one file kind with its own merge
rule, registered with the engine's policy by path prefix.

*As built (group 9).* The record and its reader are the kernel's
`project/NoteReminderFiles` (the sync policy runs on the engine's queue and decodes
change times there). Four points the decision above left open:

- A ring's change time is the time it was due, not the time it rang: that is what
  makes two machines that ring write the same bytes.
- A ring never beats a user's change, whatever the times: `unseen` is exactly "the
  last transition was a ring" (setting, snoozing, seeing and removing all clear it),
  so where exactly one side is unseen the other side wins, and only ring against
  ring or change against change goes by the later change time, a tie to the hub.
  Otherwise a laptop that wakes after a reminder's old time rings the stale
  schedule, later by the clock than the move the desk made before it, and the move
  is lost on every machine.
- A removal has no change time. Where one side removed a reminder and the other
  changed it, the change wins (as for a note) unless the change is a ring: a ring
  is the machine's clock, not the user, so a reminder seen or removed on one
  machine stays gone though another rang it before it synced. Without this, the
  common case (seen at work, the home machine off at the due time) brought the
  reminder back, unseen, on every machine at the next start at home.
- Removing a folder's last reminder, or deleting or renaming the folder, can leave
  an empty `.reminders/<folder>/`. It is left: the engine syncs files only (the
  manifest has no directory kind), the notes listing skips dot folders, and the
  start-up read only walks it.
- The start-up conversion writes through the local gate, before the link exists,
  and then reports each converted file to sync from its continuation on the shell
  thread: the engine adopts untracked files only from the walk before its first
  sync, so a conversion that landed after that walk would otherwise reach the hub
  only at the next launch.
- A pulled delete of a reminder file is not moved to the desktop trash, and a
  replaced reminder file is not kept in Note History: the engine's
  `trash_pulled_deletes` flag became a predicate by path for this.
- A reminder file whose note is gone is removed at start only with sync off. With
  sync on it is removed at the first sync of the session, checked again then:
  `.reminders/` sorts before the notes, so a first link interrupted after the
  reminders and before their notes would otherwise remove every such reminder on
  every machine.
- With sync on, the reminders overdue at start wait for the link's first outcome
  of the session, its first status past Syncing: Synced reads the folder again and
  rings what is still overdue and unseen; Offline or Stopped rings as without
  sync. No timer: the hold ends on the status change the link already reports.
  Without it, a reminder seen at work rang again at home on every launch until
  the first sync closed it. Whether sync is on is read from the setting, not the
  service: the first frame drains the start-up read before it applies settings.

*Alternative.* One synced table file: every change on two machines would conflict.

### D10. No migration

The scoped layout (`general/`, `projects/<name>-<16 hex digits>/`) was never in a
release, so nothing converts it. A notes folder a development build left in that
layout is read as what it is: top-level folders named `general` and `projects`,
the latter holding one folder per old key. Nothing moves, renames or rewrites them,
at a start, a listing or a sync, and a hub that holds them is linked like any other.
A note tab a development build saved under an old path restores at that path,
which still exists. An earlier version of this design moved the old layout once
and kept a map record to re-point tabs; it was removed with the user's decision of
2026-12-20, because it protected only unreleased data and cost a record format, a
start-up step and a second trigger on the first listing.

## Risks / Trade-offs

- [Two unsynchronised writers on the hub] → a program's plain write on the host can
  land between a machine's push and that machine's next pull and replace the pushed
  text on the hub. Accepted: the machine still holds its text in its version
  history, and the next pull shows the hub's text. Programs on the hub do not take
  part in compare-and-swap.
- [The engine cannot express union or trash-on-pull as policy] → spike first (task
  group 1); fall back to a notes reconciliation over the same transport and store.
- [A sync bug deletes notes] → pulled deletes go to the trash; a mass delete is
  held; the first link never deletes; the fault matrix and a two-client QA flow run
  on every change to the engine.
- [A restored notes folder *without* its `.sync/`] → treated as a first link, so
  deleted notes come back, but nothing is lost.
- [A restored old backup *with* a newer `.sync/`, or a clock-free rollback of single
  files] → old text looks like a local edit and is pushed. Mitigated by version
  history on every machine that then pulls it; called out in the docs.
- [The Quick Note is appended on every machine] → the both-inserted rule makes
  appends merge; property-tested.
- [Reminder merge uses wall-clock change times] → a machine with a wrong clock can
  win wrongly. Accepted: the loser is a reminder time, not note text.
- [Per-project quick notes become ordinary notes] → a behaviour loss the user
  accepted with "no link between a project and a folder"; notes a development
  build kept per project stay under `projects/<key>/`.
- [One more link per window while sync is on] → shares the ssh master with a remote
  project on the same host; measured with `tools/qa/remote.py` W/X before landing.
- [Large attachments] → the engine streams files up to its existing limit; a
  conflict on one keeps both files.

## Migration Plan

Phase 1 ships the folder layout; it reads any folder already in the notes folder
as is, so it needs no conversion and no backup step. Phase 2 is off until `notes.sync_host` is set; turning it off again leaves
every machine with its full local copy and an ignorable `.sync/`. Phase 3 has no
conversion: the per-machine reminders record was never released, so reminder files
start empty; it keeps working with sync off.

## Open Questions

- Whether the hub link can share a remote project's existing connection, not only
  its ssh master. It changes the measured cost, not the behaviour.
- The wording of the docs' backup advice.

## Found outside this change

- Remote project over a non-git host root: a file saved in the mirror under a folder
  the host's default rules ignore (e.g. `dist/a.txt`) is pushed, then the next manifest
  does not list it and the engine removes it from the mirror as a host delete (set
  aside 10 s, then gone); the host keeps it. Repro: the spike's dot-folder case
  (`MirrorSession`, local `dist/x` + `bin/x`, sync twice). Not fixed here.
