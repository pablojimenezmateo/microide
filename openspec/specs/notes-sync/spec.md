# notes-sync Specification

## Purpose
Notes sync keeps the notes tree of several machines equal through one ssh host, the
hub, without ever losing text. This spec fixes what is pushed, pulled and merged and
when, what happens to conflicts, deletes and renames, how a machine is first linked,
and what the user is shown.

## Requirements

### Requirement: One ssh host is the notes hub
The setting `notes.sync_host` SHALL name the hub as `[user@]host[:port]`; empty SHALL mean sync is off. Sync SHALL use only the ssh connection to that host's microide server. With the setting empty, microide SHALL NOT connect anywhere, read, or keep any state for sync.

#### Scenario: Sync is off
- **WHEN** `notes.sync_host` is empty and the user creates, edits and deletes notes
- **THEN** no connection is made and no sync state is written

#### Scenario: Naming the hub
- **WHEN** the user sets `notes.sync_host` to `dev@build-box` on a machine with notes
- **THEN** microide connects to that host and build-box's notes folder holds those notes as `.md` files in the same folders

### Requirement: The hub keeps the notes in its own notes folder
The hub SHALL hold the notes tree as plain files in its own notes folder, the same folder a microide running on that machine uses, created on first use. A machine SHALL ask the hub's server for that folder by the name `notes`, never by a path, and the server SHALL resolve it.

#### Scenario: The first link to a new hub
- **WHEN** a machine links to `dev@build-box`, where microide has never run
- **THEN** build-box's server creates its notes folder under its data directory, and the machine's notes are pushed into it as plain files

### Requirement: Programs on the hub can write notes
A note, attachment or folder created, changed, renamed or removed in the hub's notes folder by any program on the host SHALL reach every linked machine: while it is connected, within one round trip, the coalescing window and the transfer; otherwise at its next connection. A removal there SHALL be a pulled delete. A change that meets an unsynced edit SHALL be merged or kept twice as any two-sided change.

#### Scenario: A briefing written on the host
- **WHEN** an agent on the host writes `Briefings/2026-12-18.md` while a machine is linked and its Notes place is hidden
- **THEN** the note is on that machine without any user action

#### Scenario: Written while the machine is off
- **WHEN** an agent on the host writes `Briefings/2026-12-18.md` while a linked machine is switched off
- **THEN** the note is on that machine after its next start

#### Scenario: A rewrite under a clean tab
- **WHEN** an agent on the host rewrites a note that is open in a tab without unsaved edits on a linked machine
- **THEN** the tab shows the new text without asking

#### Scenario: A rewrite of a note edited offline
- **WHEN** an agent on the host rewrites a note that a machine edited while offline, and the machine connects
- **THEN** the two texts are merged, or the note takes the hub's text and the machine's text is kept as a conflict copy

### Requirement: A microide on the hub machine uses the hub's notes directly
On the machine that is the hub, notes SHALL NOT be synced through a link: microide SHALL read and write the notes folder as local notes, SHALL keep no sync state and SHALL show no sync status. Setting `notes.sync_host` to a host that is this machine SHALL be refused with a sentence saying this machine is the hub.

#### Scenario: Naming this machine as the hub
- **WHEN** the user sets `notes.sync_host` to a host whose notes folder is this machine's own notes folder
- **THEN** the setting is refused with the reason that this machine is the hub, and no sync state is written

### Requirement: Every machine holds every note and works offline
Every linked machine SHALL keep the whole notes tree as local files. Listing, opening, creating, editing, renaming, moving and deleting notes and folders SHALL succeed while the hub is unreachable, SHALL NOT wait for it while it is reachable, and SHALL be recorded so that they reach the hub in order on the next connection. A recorded change SHALL survive a restart.

#### Scenario: A day offline
- **WHEN** a machine with no link creates a note, renames a folder and deletes a note, is restarted, and then reaches the hub
- **THEN** all three changes were immediate locally, and after the connection the hub's tree shows all three

### Requirement: A change is pushed only against the version last agreed
Each machine SHALL remember, per file, the content it last agreed with the hub. A local change SHALL be pushed on condition that the hub still holds that content, and a push SHALL never overwrite a hub version the machine has not seen. A file the hub changed and this machine did not SHALL be pulled. A written note SHALL reach a reachable hub within 10 seconds, and repeated writes of one note in that time SHALL be one push.

#### Scenario: Two machines, different notes
- **WHEN** machine A edits `plan` and machine B edits `ideas` while both are linked
- **THEN** each machine holds both edits within 10 seconds plus the transfer

#### Scenario: The hub moved on
- **WHEN** machine A pushes `plan` after machine B already pushed a different `plan`
- **THEN** A's push is refused by the hub, B's text is not overwritten, and A merges instead

### Requirement: Edits on both sides are merged from the common version
When a note changed both here and on the hub, microide SHALL merge the two from the last agreed version. Changes to different lines SHALL both be kept. Lines both sides added at the same place, where neither changed or removed an existing line, SHALL both be kept, the hub's first. The merged text SHALL become the note here and on the hub without asking.

#### Scenario: Different paragraphs
- **WHEN** machine A changes the first line of `plan` and machine B changes the last, both offline, and both then connect
- **THEN** `plan` holds both changes on both machines and no conflict copy exists

#### Scenario: The quick note appended on two machines
- **WHEN** both machines append a line to `notes` while offline and then connect
- **THEN** `notes` ends with both lines on both machines

### Requirement: An overlap keeps both versions as two notes
When both sides changed or removed the same lines differently, or the file is not text, the note SHALL take the hub's version and this machine's version SHALL be saved beside it as `<name> (conflict, <machine>, <day> <month>)`, with a number appended when that name is taken. The conflict copy SHALL sync as an ordinary note, its row SHALL show the attention mark until it is opened, and a problem row and the notice SHALL name it. Sync SHALL NOT wait for an answer.

#### Scenario: The same line changed twice
- **WHEN** machine `laptop` and machine `desk` both rewrite the first line of `plan` offline, `desk` connects first, and `laptop` connects on 17 December
- **THEN** on both machines `plan` holds `desk`'s text and `plan (conflict, laptop, 17 Dec)` holds `laptop`'s

#### Scenario: An attachment changed on both sides
- **WHEN** two machines each replace `attachments/diagram.png` with a different image offline
- **THEN** the second to connect keeps the hub's image under that name and its own as a conflict copy

### Requirement: An edit beats a delete
A note deleted on one side and changed on the other since the last agreed version SHALL be kept with the changed text on every machine. A note deleted on one side and unchanged on the other SHALL be deleted on the hub and on every machine.

#### Scenario: Deleted here, edited there
- **WHEN** machine A deletes `plan` offline, machine B edits `plan`, and both connect
- **THEN** `plan` exists on both machines with B's text

### Requirement: A note is replaced only when its text is kept
Before sync replaces a note's text here with the hub's or with a merge, the text SHALL be kept in Note History. The kept version SHALL be the note's bytes as they are on disk, whatever their size or encoding. When it cannot be kept, a pull SHALL leave the note as it is and try again at the next sync, and a merge SHALL instead keep both: the hub's text in the note and this machine's in a conflict copy. Each note left this way SHALL be counted in one news row, which SHALL stop counting it when the note is updated or gone.

#### Scenario: A note larger than the editor opens
- **WHEN** a note of 600 MiB changed on the hub and this machine pulls it
- **THEN** the 600 MiB it replaces here are kept whole as a version and the note is updated

#### Scenario: Note History cannot be written
- **WHEN** the hub holds a newer `plan` and this machine cannot write a version of its own `plan`
- **THEN** `plan` keeps its text here, news says `1 note was not updated from the hub` with the reason, and once Note History can be written the next sync updates `plan`, keeps the old text as a version and the news goes

### Requirement: A pulled delete goes to the trash
A note, attachment or folder that a pull removes SHALL be moved to this machine's desktop trash, not unlinked, and an open tab of it SHALL close as it does when the note is deleted here. When the trash is unavailable the file SHALL stay, and the failure SHALL be reported once for each note; it SHALL stop counting when the note has gone or the hub holds it again.

#### Scenario: A note deleted on another machine
- **WHEN** machine A deletes `plan` and machine B, where `plan` is unchanged and open, pulls
- **THEN** on B the tab closes and `plan.md` is in B's desktop trash

### Requirement: An edit follows a rename
When a note or folder was renamed or moved on one side and a note under it was changed on the other since the last agreed version, the changed text SHALL end up under the new name, and the old name SHALL NOT reappear.

#### Scenario: Renamed here, edited there
- **WHEN** machine A renames `plan` to `roadmap` offline, machine B edits `plan`, and both connect
- **THEN** both machines hold `roadmap` with B's text and neither holds `plan`

#### Scenario: A folder renamed while a note was added to it
- **WHEN** machine A renames folder `Work` to `Job` and machine B, offline, edits `Work/todo`
- **THEN** both machines hold `Job/todo` with B's text

### Requirement: The first link only adds
The first sync of a machine with a hub SHALL delete and overwrite nothing on either side. A file only one side holds SHALL be copied to the other. A file both hold with the same content SHALL be agreed as it is. A file both hold with different content SHALL be kept twice, as on an overlap. A machine whose sync state is missing or unreadable SHALL be treated as linking for the first time.

#### Scenario: Two machines that both have notes
- **WHEN** machine A holds `General/ideas` and `General/todo`, machine B holds `General/todo` with other text and `Work/plan`, A links first and B second
- **THEN** both end with `ideas`, `plan`, `todo` and one conflict copy of `todo`, and nothing was deleted

### Requirement: A mass delete is held
When one sync would remove from this machine more than a quarter of its notes and at least 20 of them, because they were removed on the hub, the removals SHALL be held, everything else SHALL sync, and a problem row and a sticky notice SHALL say how many notes would be removed, with `Delete Them` and `Keep Them`. `Delete Them` SHALL apply the removals. `Keep Them` SHALL keep this machine's notes and put them back on the hub. Removals this machine applied for the hub in the last 10 seconds SHALL count with those of the sync that follows, and SHALL be put back and held with them when the total is over the line. Removals applied longer ago than that are not counted and stay in this machine's desktop trash, where "A pulled delete goes to the trash" put them.

#### Scenario: Notes removed on the hub
- **WHEN** another machine, or someone on the host, removes 300 notes from the hub while this machine holds them
- **THEN** this machine still holds all 300 and is notified, and `Keep Them` puts the 300 back on the hub

#### Scenario: The removals arrive in two syncs
- **WHEN** 5 notes of 40 are removed on the hub and synced, and 25 more are removed and synced
- **THEN** all 30 are held and the 5 are back in their folders when the second sync follows within 10 seconds, and when it follows later the 5 stay in the desktop trash and 25 are held

### Requirement: A note removed outside microide comes back
A note, attachment or folder removed from a linked machine's own notes folder by another program, while its last agreed version is still on the hub, SHALL be restored from the hub at the next sync and SHALL NOT be deleted on the hub; a removal from a machine's folder SHALL reach the hub only when it is made in microide. Removals in the hub's own folder are covered by "Programs on the hub can write notes".

#### Scenario: The notes folder was emptied by another program
- **WHEN** another program empties a linked machine's notes folder of 300 notes
- **THEN** after the next sync the folder holds all 300 again, and the hub and the other machines never lost a note

### Requirement: A rename made outside microide is a rename
A note renamed or moved in a linked machine's notes folder by another program while microide was not running SHALL be carried to the hub as a rename at the next start, not as a delete and a new note.

#### Scenario: A note renamed while microide was closed
- **WHEN** another program renames `Work/plan.md` to `Work/roadmap.md` while microide is not running, and microide starts
- **THEN** the hub holds `Work/roadmap.md` and no `Work/plan.md`, and no machine pulled `plan` again

### Requirement: Changes made outside microide are picked up
A note created, edited or renamed by another program in this machine's notes folder SHALL be synced at the next start, each time the link connects to the hub, when the Notes place's own watch reports the change, and when `notes-sync` runs; an edit to a note already synced SHALL also travel at any other sync. microide SHALL NOT keep a watch on the notes folder for sync alone.

#### Scenario: A note edited by another program
- **WHEN** another program writes new text into `General/todo.md` while microide is running with the Notes place hidden, and the user runs `notes-sync`
- **THEN** the hub holds the new text

#### Scenario: A note created by another program while the Notes place is closed
- **WHEN** another program creates `Work/import.md` while microide is running, linked and connected, with the Notes place hidden
- **THEN** the hub does not get it from a pull or a push of another note, and gets it at the next `notes-sync`, the next connection to the hub, or the next start

#### Scenario: Notes written while microide was closed
- **WHEN** another program creates `Work/import.md` and edits `General/todo.md` while microide is not running, and microide starts
- **THEN** after the first sync the hub holds both

### Requirement: A replaced version can be read again
When a pull or a merge replaces a note's text on this machine, the replaced text SHALL always be kept here. When the user saves a note, the text the save replaces SHALL be kept too, with sync on or off, unless the note's last kept version is younger than `notes.history_interval_minutes` (10 by default). Versions SHALL be kept for `notes.history_days` (90 by default), however many they are; older ones SHALL be removed when microide starts, never on the thread that paints, and only by an age read from the user's own settings: a start in safe mode, or one whose settings file is unreadable, was read from its backup, or holds no valid age, SHALL remove none, and neither SHALL any start while a damaged settings file is still set aside beside it, since the user's own age may be in that file. Changing the setting SHALL remove nothing before the next start. Kept versions SHALL NOT be synced, and keeping them SHALL NOT link a machine to a hub. A note's versions SHALL be listed for the active note by a `Note History…` command, each opening read-only against the note as it is now. A note renamed or moved in the Notes place, or inside a folder renamed or moved there, SHALL keep its versions under its new name. An open version SHALL offer `Restore as a Copy`, which writes its text to a new note beside the note, and `Replace With This Version`, which SHALL keep the note's current text as a version before replacing it and SHALL write nothing when it cannot, or when the note changed after its text was kept. A move onto a name that has versions of its own SHALL keep both sets, and a version that cannot be moved SHALL stay where it is.

#### Scenario: A merge the user dislikes
- **WHEN** a merge changed `plan` and the user runs `Note History…` on it
- **THEN** the version from before the merge is listed and opens beside the current text

#### Scenario: Going back to this morning's text
- **GIVEN** sync is off
- **WHEN** the user saves `plan` every minute for an hour
- **THEN** `Note History…` lists a version for about every 10 minutes of it, each with the text a save replaced

#### Scenario: Versions past their age
- **WHEN** microide starts and `plan` has versions 100 and 80 days old
- **THEN** the first is removed and the second is still listed

#### Scenario: The settings cannot be read
- **GIVEN** `notes.history_days` is 3650 and `plan` has a version 100 days old
- **WHEN** microide starts and the settings file cannot be read
- **THEN** that version is still listed

#### Scenario: The start after a damaged settings file
- **GIVEN** `notes.history_days` was 3650, the settings file was damaged, and a start set it aside and wrote new settings
- **WHEN** microide starts again
- **THEN** a version 100 days old is still listed, until the user removes the damaged file

#### Scenario: History follows a rename
- **WHEN** `plan` has a version from before a merge and the user renames it to `roadmap`, then moves it to `Archive`
- **THEN** `Note History…` on `Archive/roadmap` lists that version

#### Scenario: Taking a version back
- **WHEN** the user opens the version of `plan` from before a merge and chooses `Replace With This Version`
- **THEN** `plan` holds that version's text, and `Note History…` lists the text it had a moment ago as the newest version

### Requirement: Sync state lives with the notes and is not synced
The record of what was last agreed with the hub SHALL be kept inside the notes folder, in a hidden folder that is never listed, searched or pushed. A notes folder restored from a backup together with that record SHALL pull the changes it missed and SHALL NOT push its older text over newer text on the hub.

#### Scenario: A restored backup
- **WHEN** a machine's notes folder, sync state included, is replaced by last week's backup and the machine connects
- **THEN** it receives this week's changes and the hub's notes are unchanged

### Requirement: One microide window syncs a notes folder at a time
Only one microide window SHALL sync a notes folder at a time. A second window on the same notes folder SHALL NOT connect to the hub, start a sync or write anything in the sync state. Its status line SHALL read `Offline · Another microide window syncs these notes.`, and its notes SHALL stay fully usable on disk. When the syncing window closes, for any reason, the second window SHALL take over the sync without the user's asking.

#### Scenario: Two windows on one notes folder
- **WHEN** a second microide window starts while the first syncs the same notes folder, and the user edits a note in the second
- **THEN** the second window's line reads `Offline · Another microide window syncs these notes.`, the edit is saved on disk, and the first window pushes it

#### Scenario: The syncing window closes
- **WHEN** the first window quits or crashes
- **THEN** the second window starts syncing, with no `Retry`

### Requirement: Many notes are pushed in batches
A sync that has several notes to push SHALL send up to 64 of them, or 1 MiB of text, before it waits for an answer; a larger note goes alone. Each note SHALL keep its own precondition and its own answer: one that conflicts or is refused SHALL NOT hold back the others, and a note SHALL count as pushed only when its own answer has arrived. What a batch is about to send SHALL be recorded on disk before the first note of it is sent, so that neither a lost link nor the end of the process turns a note the hub already took into a conflict.

#### Scenario: microide is killed in the middle of a batch
- **WHEN** the hub has taken 9 of 20 notes, microide is killed before an answer arrives, one of the 9 is edited here, and microide starts again
- **THEN** all 20 notes are on the hub, the edited one with its edit, and there is no conflict copy

### Requirement: Sync never blocks the window
No sync work SHALL run on the thread that paints and handles input. A hub that is slow, unreachable or refusing SHALL NOT delay typing, saving, opening a note or quitting; quitting SHALL wait at most 2 seconds for pushes in flight and leave the rest recorded.

#### Scenario: Quitting on a dead link
- **WHEN** the link to the hub is dead with three changes waiting and the user quits
- **THEN** microide exits within 2 seconds and the three changes are pushed after the next start

### Requirement: A note the hub cannot read is kept
A note the hub's own folder holds but the hub cannot read (its permissions, a read error) SHALL be listed as present and unreadable. A linked machine SHALL keep its copy and its reminders, SHALL NOT fetch, delete or move it, and SHALL count it in the status line's reason. An edit to it made on a linked machine SHALL be tried once per sync and kept here while the hub refuses it. When the hub can read it again it SHALL sync as any note.

#### Scenario: A note made unreadable on the hub
- **WHEN** a program on the hub removes every permission from `plans.md`, which a linked machine holds
- **THEN** the linked machine keeps `plans.md` and its reminder, a notice names `plans.md` as a file the hub cannot read, and a later sync after the permissions return pulls the hub's version and closes the notice

### Requirement: The Notes place says how sync is
While `notes.sync_host` is set, the Notes place SHALL show one status line: `Synced with <host> · <time>` (the local time the last sync in this window settled, with its date when not today; no time before the first), `Syncing…`, `Offline · <n> changes waiting` (with the reason first when the line stays offline until a retry or another window: `Offline · <reason>`), or the reason sync cannot run, with `Retry`. `notes-sync` SHALL start a sync now. `notes-sync-waiting` SHALL list the changes the line counts as waiting, one per change, and open the note of a waiting save. The control channel's `ui` query SHALL report the same state and the number of waiting changes. With the setting empty the line SHALL NOT be shown.

#### Scenario: Working offline
- **WHEN** the hub is unreachable and the user edits two notes
- **THEN** the line reads `Offline · 2 changes waiting`, `notes-sync-waiting` lists the two notes, and the line reads `Synced with build-box · 14:02` once the hub is back and both are pushed at 14:02

#### Scenario: The hub refuses a save
- **WHEN** the hub cannot write `plans.md` (its folder there is read-only) and the user saves it
- **THEN** the save is not counted as waiting: the line adds `1 save refused`, a notice names `plans.md` and the hub's reason with `Retry` and `Replace on Host`, and a `Retry` after the folder is writable pushes it and closes the notice

### Requirement: What needs the user is listed under the status line
Each thing sync needs the user for SHALL be one row under the status line of the Notes place, which SHALL open and close like a folder while there is one: removals held, each save the hub refused, each unopened conflict copy, the notes the hub cannot read, and news (paths refused from the hub, a failed move to the trash, notes not updated because their text could not be kept, a sync state set aside, another hub). A row SHALL offer the actions of its problem in its context menu; Enter or a click on it SHALL do only what cannot lose a note (`Open Copy`, `Retry`). A row SHALL go when its problem is solved; news SHALL go when it is dismissed, when sync is turned off, or at a restart, and dismissed news SHALL come back only when there is more of it than was dismissed, or after all of it was settled.

One notice SHALL speak for all of them: with one problem it is that problem's sentence and actions, with more it is `Notes sync needs you: <n> things` with `Show`. It SHALL appear when a new problem arrives while the rows are not shown, SHALL come back after it was closed when another note or another kind of problem joins, SHALL NOT come back for a lower count or a new wording of what was told, and SHALL close when the rows are opened or no problem is left. `notes-sync-problems` SHALL show the rows, and the control channel's `ui` query SHALL list them.

#### Scenario: Two things at once
- **WHEN** the hub refuses a save and a note is kept twice while another sidebar place is shown
- **THEN** one notice says `Notes sync needs you: 2 things`, and its `Show` opens the Notes place with both rows under the status line

#### Scenario: A second note that cannot go to the trash
- **WHEN** the user dismissed the news that one note could not be moved to the trash, and then a second one cannot be moved
- **THEN** the row and the notice are back and speak of 2 notes

#### Scenario: Enter on held removals
- **WHEN** the user presses Enter on the row that asks whether to remove 300 notes
- **THEN** nothing is removed; `Delete Them` is in the row's menu

### Requirement: What the hub sends is untrusted
Every path, name and content received from the hub SHALL be treated as untrusted. A listing that holds a path that is absolute or leaves the notes folder SHALL be refused whole: nothing of it SHALL be written, sync SHALL stop until the hub sends a listing without one, and the status line SHALL say why. A path that names the hidden sync folder SHALL be refused alone, reported once, and SHALL NOT be written. A damaged sync state SHALL be read up to the damage and the rest treated as never agreed.

#### Scenario: A forged path
- **WHEN** the hub lists a file `../../.ssh/authorized_keys`
- **THEN** the whole listing is refused, nothing is written on this machine, and the status line says the hub sent a path outside the notes folder

#### Scenario: A hub that lists its own sync state
- **WHEN** the hub lists `.sync/state` beside its notes
- **THEN** the notes sync, nothing under `.sync` is written here, and the refusal is reported once
