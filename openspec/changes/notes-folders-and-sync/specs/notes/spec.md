# Spec Delta

## ADDED Requirements

### Requirement: The notes folder is one tree the user owns
Under the notes folder, every folder whose name does not start with a dot and is not `attachments` SHALL be a notes folder, to any depth, and SHALL hold notes and notes folders. Notes MAY sit at the root. microide SHALL give no folder a meaning of its own: no folder belongs to a project, and none is created except by the user, by the migration, or by a sync.

#### Scenario: A nested folder
- **WHEN** the user creates the folder `Work`, the folder `Clients` inside it and the note `acme` inside that
- **THEN** `Work/Clients/acme.md` exists under the notes folder

#### Scenario: The same notes in every project
- **WHEN** the user creates `Work/plan` while project A is current and then switches to project B
- **THEN** `Work/plan` is listed and opens in B as it did in A

### Requirement: The old layout is migrated once
On the first start that finds `general/` or a `projects/` folder whose children are named as project keys, microide SHALL rename `general` to `General` and each `projects/<key>` to a top-level folder named after that project: the recent project's name, else the name part of the key. A name already taken SHALL get the smallest free number appended. No note's text SHALL change.

#### Scenario: Two projects and General
- **WHEN** the notes folder holds `general/ideas.md`, `projects/taskflow-16cda35a3934521a/plan.md` and `projects/server-0f3a…/deploy.md`
- **THEN** after the start it holds `General/ideas.md`, `taskflow/plan.md` and `server/deploy.md`, and no `projects` folder

#### Scenario: Two checkouts of one project
- **WHEN** two project keys both carry the name `microide`
- **THEN** their notes are in `microide` and `microide 2`

#### Scenario: A second start reads only the record
- **WHEN** the migration record says the migration is done and microide starts again
- **THEN** the record is read and no notes folder is listed, read or changed

### Requirement: An old layout put back later is migrated when the notes are next listed
When the notes root is first listed in a session for its own reasons (the Notes place shown, a note opened, Go to Note) and the listing shows a `projects/` folder whose children are named as project keys, microide SHALL run the same migration then, moving a `general/` beside it in the same run, at no extra read of the root, and SHALL add its moves to the one migration record. A `general/` alone SHALL stay as it is. Open tabs and pending reminders SHALL follow each moved folder.

#### Scenario: A backup restored after the migration
- **WHEN** the record says the migration is done, the user restores `projects/taskflow-16cda35a3934521a/plan.md` from a backup and then shows the Notes place
- **THEN** the note moves to `taskflow/plan.md`, the place lists `taskflow`, and a tab of the old path shows the new one

#### Scenario: A general folder put back alone
- **WHEN** the record says the migration is done and the notes folder holds `General/` and a restored `general/`, and no `projects/`
- **THEN** `general` is left as it is and listed as a folder named `general`

### Requirement: What pointed at a migrated note still does
After the migration of the old layout, a note tab restored from any project's session SHALL open the note at its new path, whenever that project is next opened, and a pending reminder SHALL be on the same note with the same due time.

#### Scenario: A tab restored after the migration
- **WHEN** a project's session held a tab of `projects/taskflow-16cda35a3934521a/plan.md` and the project is opened a month after the migration
- **THEN** the tab is restored showing `taskflow/plan`

## MODIFIED Requirements

### Requirement: Notes live in one folder outside every repository
Notes SHALL be stored under the user's data directory, in `microide/notes/`, as one tree of folders (see "The notes folder is one tree the user owns"). microide SHALL NOT create or write any note file inside a project's folder. A folder SHALL be created when the user creates it or when its first note or attachment is created, not before.

#### Scenario: First note of a local project
- **WHEN** the user creates the folder `Work` and the note `plan` in it while a local project is open
- **THEN** `Work/plan.md` exists under the notes folder, and the project's own folder and its `git status` are unchanged

#### Scenario: A note that belongs to no project
- **WHEN** the user creates the note `ideas` with no folder selected
- **THEN** `ideas.md` exists directly under the notes folder

#### Scenario: A project that never had a note
- **WHEN** a project is opened, used and closed without creating a note
- **THEN** nothing under the notes folder was created or changed

### Requirement: Notes are always on this machine
Every note SHALL be stored on the machine microide runs on, whatever kind of project is open and whether or not notes are synced (see `notes-sync`). Listing, opening, saving, attaching to, moving or deleting a note SHALL NOT wait for any host and SHALL work while every host is unreachable.

#### Scenario: A remote project with its host down
- **WHEN** a remote project is open, its host is unreachable, and the user opens and edits a note
- **THEN** the note opens, is edited and is written at once

#### Scenario: The notes hub is down
- **WHEN** notes are synced, the hub is unreachable, and the user creates and edits a note
- **THEN** the note is created and written at once, and it reaches the hub after the link returns

### Requirement: A note is a plain Markdown file named by its name
A note named `<name>` SHALL be the file `<name>.md` directly inside its folder. The bytes of the file SHALL be exactly the text of the note: microide SHALL NOT add front matter, an identifier, a title line or any other content of its own.

#### Scenario: A new note
- **WHEN** the user creates the note `plan` and types nothing
- **THEN** `plan.md` exists and is empty

#### Scenario: What is typed is what is stored
- **WHEN** the user types `call the bank` into a new note and the note is written
- **THEN** the file holds exactly `call the bank`

#### Scenario: A file put there by another program
- **WHEN** another program writes `imported.md` into a notes folder
- **THEN** microide treats it as the note `imported`, and opening and saving it without an edit leaves its bytes unchanged

### Requirement: A note name must be usable as a file name
Creating or renaming a note or a folder SHALL be refused, with the reason shown in the name prompt, when the name is empty, starts with a dot, contains `/` or a control character, is `attachments` for a folder, or is already the name of a note, or of a folder, in that folder. A refused name SHALL change nothing on disk.

#### Scenario: A duplicate name
- **WHEN** a folder holds `plan` and the user tries to create another note named `plan` in it
- **THEN** no file is created or replaced and the reason names the existing note

#### Scenario: A path as a name
- **WHEN** the user types `../outside` as a note's name
- **THEN** the name is refused and no file is written outside the note's folder

#### Scenario: A reserved folder name
- **WHEN** the user tries to create a folder named `attachments` or `.hidden`
- **THEN** the name is refused and no folder is created

### Requirement: A note's tab and breadcrumb name the note, not its file
A note's tab SHALL be titled with the note's name, without the `.md` suffix. When two open tabs would read the same, a note's tab SHALL be told apart by the name of its folder, or `Notes` for a note at the root. The note's breadcrumb SHALL read `Notes`, then each folder of its path, then its name, and its reading view's tab and breadcrumb SHALL read as the note's do. A note's tab and its reading view's tab SHALL carry the Notes mark, the rail's Notes glyph, in the tab's leading slot when the tab is wide enough to hold it; no other tab carries it, and a compare tab of a note keeps its Changes mark.

#### Scenario: A file in the notes that is not a note
- **WHEN** a file kept in the notes folder that is not a note, such as `attachments/empty.txt`, opens in a tab
- **THEN** its tab keeps its file name, extension included: `empty.txt`
- **AND** it saves and wraps as an ordinary file: it follows `editor.autosave` and `editor.wrap`, shows the unsaved dot, asks before closing unsaved and gets the save-time fixes; `notes.md.txt` is such a file

#### Scenario: Two notes of one name
- **WHEN** `taskflow/todo` and `General/todo` are both open
- **THEN** their tabs read `todo — taskflow` and `todo — General`, and the second one's breadcrumb reads `Notes › General › todo`

#### Scenario: A nested note
- **WHEN** `Work/Clients/acme` is open
- **THEN** its breadcrumb reads `Notes › Work › Clients › acme`

### Requirement: The quick note is one chord away
The Quick Note command SHALL open the note named `notes` at the root of the notes folder, creating it empty if there is none, and SHALL place the caret at the end of its text with the editor focused. It SHALL be the same note in every project. Its default chord SHALL be `Ctrl+Shift+B` and SHALL work while a terminal has the keyboard. With no project open the command SHALL be unavailable and SHALL create no file, because an editor tab needs an open project.

#### Scenario: First use in a project
- **WHEN** the user presses the chord and no root note `notes` exists
- **THEN** `notes.md` is created at the root of the notes folder and open, and typing appends to it

#### Scenario: The same note from another project
- **WHEN** the user appends a line to the quick note in project A, switches to project B and presses the chord
- **THEN** the note that opens ends with that line

#### Scenario: From a terminal
- **WHEN** a terminal pane has the keyboard and the user presses the chord
- **THEN** the quick note is focused in the editor and the terminal's program receives no key

#### Scenario: No project is open
- **WHEN** the user presses the chord with no project open
- **THEN** no note is created or opened

#### Scenario: The quick note is already open
- **WHEN** the quick note is open in a background tab with text in it and the user presses the chord
- **THEN** that tab is focused with the caret after the last character and no second tab opens

### Requirement: Renaming a note renames its file
Renaming a note SHALL rename its file within its folder, keep its text and its unwritten edits, and re-point every open tab of it. Links to the note in other notes SHALL NOT be rewritten.

#### Scenario: Rename an open note with unwritten edits
- **WHEN** the user renames `plan` to `roadmap` straight after typing in it
- **THEN** `roadmap.md` holds the typed text, `plan.md` no longer exists, and the tab is titled `roadmap`

### Requirement: Deleting a note moves it to the trash
Deleting a note SHALL move its file to the desktop trash, close its tab in every open project without a prompt, remove it from the list, and say in one notification that the note was moved to the trash. Before the file moves, a tab of the note whose text differs from its file SHALL be written to it, so that the copy in the trash holds what the tab showed. If that write fails, the note SHALL NOT be moved, and the failure SHALL be reported. A note that could not be moved to the trash SHALL stay where it is, with the reason reported and no other notification.

#### Scenario: Delete an open note
- **WHEN** the user deletes a note that is open in a tab
- **THEN** the tab closes, the file is in the desktop trash and can be restored from it, the note is no longer listed, and one notification reads `Moved “plan” to the trash`

#### Scenario: Delete a note straight after typing in it
- **WHEN** the user types in `draft` and deletes it before the edits are saved
- **THEN** the `draft.md` in the desktop trash holds the typed text

#### Scenario: The typed text cannot be written
- **WHEN** the user deletes a note with unsaved edits and writing them fails
- **THEN** the file, its tab and its edits are unchanged, nothing is in the trash, and a notification gives the reason

#### Scenario: The trash is unavailable
- **WHEN** moving the note to the trash fails
- **THEN** the file and its tab are unchanged and a notification gives the reason

### Requirement: Notes cost nothing until they are used
Until the Notes place is first shown or a note is first opened in a session, microide SHALL NOT read, watch or stat the notes folder and SHALL NOT allocate for notes. The exceptions are: until the migration record says it is done, the notes folder SHALL be listed once at startup to move the old layout; the reminders folder (see `note-reminders`) SHALL be listed once at startup, and a note's file SHALL be read only to word a reminder that rings; and while `notes.sync_host` is set, sync (see `notes-sync`) SHALL run from startup off the window's thread. With notes in use and nothing changing, a frame SHALL derive no damage from any notes surface, and no timer or wake SHALL exist on behalf of notes, except the one wall-clock alarm that exists only while a reminder is pending and the hub link's own heartbeat while sync is on.

#### Scenario: A project with many notes that are never opened
- **WHEN** the notes folder holds 500 notes, sync is off, a project is opened and the Notes place is never shown
- **THEN** no notes folder is read and no watch is placed on one

#### Scenario: Idle with the Notes place showing
- **WHEN** the Notes place is showing, every note is written and no file changes
- **THEN** a settled frame derives no damage and the process is not woken for notes

#### Scenario: Notes with no reminder
- **WHEN** microide starts with notes, no reminder and sync off
- **THEN** the reminders folder is listed once, and no alarm thread, timer or connection exists

#### Scenario: A collapsed folder
- **WHEN** the Notes place is shown with the folder `Archive` of 2 000 notes collapsed
- **THEN** `Archive`'s contents are not read

## REMOVED Requirements

### Requirement: A project's notes are found by the project's state key
**Reason**: The key is derived from the project's local path, so it differs on every machine and breaks when a project moves; notes cannot be synced under it. Folders the user owns replace it, and no project owns notes any more.
**Migration**: Each `projects/<key>` folder is renamed once to a top-level folder named after its project (see "The old layout is migrated once"). Find a project's old notes in the folder with the project's name.
