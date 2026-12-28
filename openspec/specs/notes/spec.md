# notes Specification

## Purpose
Notes are Markdown files in one tree of folders the user owns, the same in every
project and outside every repository. This spec fixes where they are stored, how they are
named, how a note opens and saves itself, the quick note, deletion, and the
rule that notes cost nothing until they are used.

## Requirements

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

### Requirement: A note opens as an editor tab of the current project
Opening a note SHALL open it in the editor as a text tab in the focused editor group of the current project, with every editing feature a text file has. Opening a note that is already open in that project SHALL focus its tab. A note's tab SHALL be restored with the session of the project it was open in.

#### Scenario: A General note inside a project
- **WHEN** the user opens the General note `ideas` while project A is current
- **THEN** `ideas` is a tab in A's focused editor group and A stays the current project

#### Scenario: Restored with the project
- **WHEN** project A is closed with a note tab open and is opened again
- **THEN** the note's tab is restored where it was

#### Scenario: The same General note in two projects
- **WHEN** `ideas` is open in projects A and B, and the user edits it in A
- **THEN** once the note is written, B's tab shows the same text without asking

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

### Requirement: A note wraps its words
A note's tab SHALL open with word wrap on, whatever the editor's `editor.wrap` setting, and View > Word Wrap SHALL toggle wrap for that tab only.

#### Scenario: A long sentence in a note
- **WHEN** `editor.wrap` is `off` and the user opens a note and types a sentence wider than the editor
- **THEN** the sentence wraps at the editor's edge, and a project file opened afterwards does not wrap

### Requirement: Notes save themselves
A note with edits that are not yet on disk SHALL be written after the editor's autosave delay has passed without a further edit, whatever the value of `editor.autosave`. The write SHALL store the buffer as it is, without formatting or save-time fixes. Closing the note's tab, switching or closing its project, and quitting SHALL write it first and SHALL NOT ask whether to save it. While the note or a folder over it is being renamed, moved or deleted nothing SHALL be written to it; its edits SHALL be written as soon as that is over, under the name it then has.

#### Scenario: Autosave is off
- **WHEN** `editor.autosave` is `off`, the user types in a note and then stops
- **THEN** the note's file holds the new text once the autosave delay has passed, and a project file edited in the same session is still unsaved

#### Scenario: Closed straight after typing
- **WHEN** the user types in a note and closes its tab before the delay has passed
- **THEN** the tab closes without a prompt and the file holds the typed text

#### Scenario: The delay passes during a rename
- **WHEN** the user types in a note and renames its folder, and the delay passes, or the user switches project, before the rename is done
- **THEN** the note's file in the renamed folder holds the typed text without a further edit, and the old folder is gone

#### Scenario: Quit with an unwritten note
- **WHEN** the user quits within the delay after typing in a note and no other document is unsaved
- **THEN** microide exits without a save prompt and the file holds the typed text

### Requirement: A note that cannot be written is reported and kept
When writing a note fails, the failure SHALL be reported once with its reason, the tab SHALL keep the text, and from then until a write of it succeeds the note SHALL be treated as an unsaved document: its tab shows the dirty dot and closing it asks before discarding.

#### Scenario: The notes folder is read-only
- **WHEN** a note is edited while its folder cannot be written
- **THEN** one notification names the note and the reason, the text stays in the tab with the dirty dot, and closing the tab asks before discarding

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


### Requirement: A delete can be undone while its notification shows
The notification of a deleted note or folder SHALL offer `Undo`. Undo SHALL move what that delete put in the desktop trash back to where it was: the note with the attachments deleted with it, or the folder with everything in it, and the reminders the delete removed. It SHALL NOT reopen the tabs the delete closed. For notes sync the restore SHALL be an ordinary local change, so a delete that already reached the hub comes back as the same note on every machine, never as a conflict copy. Undo SHALL be refused, with the reason and with nothing moved, when a note or folder has that name again or when the item is no longer in the trash. The offer SHALL end with the notification or with the next delete; there SHALL be no list of deleted notes on the desktop, and an older delete is restored from the desktop trash. Only that notification SHALL reach Undo, and nothing SHALL run, be watched or be written to disk for the offer.

#### Scenario: Undo right after a delete
- **WHEN** the user deletes `plan`, which links `attachments/sketch.png` and has a reminder, and chooses `Undo` on `Moved “plan” to the trash`
- **THEN** `plan.md` and `sketch.png` are back in their folder, the reminder is pending again, the row is selected, and the notification reads `Put back “plan”`

#### Scenario: The delete had synced
- **WHEN** the delete of `plan` reached the hub and another machine before the user chose `Undo`
- **THEN** after the next sync both machines and the hub hold `plan` with its text, and no conflict copy exists

#### Scenario: The name is taken again
- **WHEN** a note named `plan` was created in that folder before the user chose `Undo`
- **THEN** the new note is untouched, the deleted one stays in the trash, and the notification reads `Could not put back “plan”: that name is taken again`

#### Scenario: A second delete
- **WHEN** the user deletes `plan` and then `other`
- **THEN** only the delete of `other` can be undone

### Requirement: Renaming a note renames its file
Renaming a note SHALL rename its file within its folder, keep its text and its unwritten edits, and re-point every open tab of it. Links to the note in other notes SHALL NOT be rewritten.

#### Scenario: Rename an open note with unwritten edits
- **WHEN** the user renames `plan` to `roadmap` straight after typing in it
- **THEN** `roadmap.md` holds the typed text, `plan.md` no longer exists, and the tab is titled `roadmap`

### Requirement: Notes are not project files
A note SHALL NOT appear in the Files tree, in Quick Open's file list or in project search results. A note's tab SHALL carry no git status mark, and opening a note SHALL NOT start or notify a language server.

#### Scenario: Project search for a word that is only in a note
- **WHEN** the user runs a project search for a word that occurs only in a project note
- **THEN** the search reports no match

#### Scenario: A project note in a repository
- **WHEN** a project note is open in a project that is a git repository
- **THEN** its tab shows no git mark and the Changes place does not list it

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

### Requirement: The notes folder is one tree the user owns
Under the notes folder, every folder whose name does not start with a dot and is not `attachments` SHALL be a notes folder, to any depth, and SHALL hold notes and notes folders. Notes MAY sit at the root. microide SHALL give no folder a meaning of its own: no folder belongs to a project, and none is created except by the user or by a sync. Folders an earlier build left, such as `general` and `projects`, are notes folders like any other and SHALL be neither moved, renamed nor rewritten.

#### Scenario: A nested folder
- **WHEN** the user creates the folder `Work`, the folder `Clients` inside it and the note `acme` inside that
- **THEN** `Work/Clients/acme.md` exists under the notes folder

#### Scenario: The same notes in every project
- **WHEN** the user creates `Work/plan` while project A is current and then switches to project B
- **THEN** `Work/plan` is listed and opens in B as it did in A

#### Scenario: Folders an earlier build left
- **WHEN** the notes folder holds `general/ideas.md` and `projects/taskflow-16cda35a3934521a/plan.md` from a build before folders
- **THEN** the Notes place lists the top-level folders `general` and `projects`, both notes keep their bytes and paths through a start and a sync, and a linked machine receives them under the same paths
