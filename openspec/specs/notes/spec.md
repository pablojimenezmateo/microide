# notes Specification

## Purpose
Notes are Markdown files that belong to a project, or to no project, without
living in any repository. This spec fixes where they are stored, how they are
named, how a note opens and saves itself, the quick note, deletion, and the
rule that notes cost nothing until they are used.

## Requirements

### Requirement: Notes live in one folder outside every repository
Notes SHALL be stored under the user's data directory, in `microide/notes/`: `general/` holds the notes that belong to no project and `projects/<key>/` holds one project's notes. microide SHALL NOT create or write any note file inside a project's folder. A scope's folder SHALL be created when its first note or attachment is created, not before.

#### Scenario: First note of a local project
- **WHEN** the user creates the note `plan` in a project that has no notes
- **THEN** `projects/<key>/plan.md` exists under the notes folder, and the project's own folder and its `git status` are unchanged

#### Scenario: A note that belongs to no project
- **WHEN** the user creates the note `ideas` in General
- **THEN** `general/ideas.md` exists under the notes folder

#### Scenario: A project that never had a note
- **WHEN** a project is opened, used and closed without creating a note
- **THEN** no folder for it exists under `projects/`

### Requirement: Notes are always on this machine
A remote project's notes SHALL be stored on the machine microide runs on, in the same layout as a local project's. Listing, opening, saving, attaching to or deleting a note SHALL NOT send any request to a host and SHALL work while the project's host is unreachable.

#### Scenario: A remote project with its host down
- **WHEN** a remote project is open, its host is unreachable, and the user opens and edits one of its notes
- **THEN** the note opens, is edited and is written, and no request for it is queued for the host

### Requirement: A project's notes are found by the project's state key
The `<key>` of a project's notes folder SHALL be the name of that project's state directory. Opening the same project again SHALL show the same notes. A project opened from a different folder SHALL have its own, separate notes.

#### Scenario: The project is opened again
- **WHEN** a project with three notes is closed and opened again from the same folder
- **THEN** the same three notes are listed

#### Scenario: The project's folder was moved
- **WHEN** a project's folder is renamed on disk and opened from its new path
- **THEN** its notes list is empty, and the notes written under the old path are still on disk, unchanged

#### Scenario: Two worktrees of one repository
- **WHEN** two worktrees of the same repository are open as two projects
- **THEN** a note created in one is not listed in the other

### Requirement: A note is a plain Markdown file named by its name
A note named `<name>` SHALL be the file `<name>.md` directly inside its scope's folder. The bytes of the file SHALL be exactly the text of the note: microide SHALL NOT add front matter, an identifier, a title line or any other content of its own.

#### Scenario: A new note
- **WHEN** the user creates the note `plan` and types nothing
- **THEN** `plan.md` exists and is empty

#### Scenario: What is typed is what is stored
- **WHEN** the user types `call the bank` into a new note and the note is written
- **THEN** the file holds exactly `call the bank`

#### Scenario: A file put there by another program
- **WHEN** another program writes `imported.md` into a scope's folder
- **THEN** microide treats it as the note `imported`, and opening and saving it without an edit leaves its bytes unchanged

### Requirement: A note name must be usable as a file name
Creating or renaming a note SHALL be refused, with the reason shown in the name prompt, when the name is empty, starts with a dot, contains `/` or a control character, or is already the name of a note in that scope. A refused name SHALL change nothing on disk.

#### Scenario: A duplicate name
- **WHEN** the scope holds `plan` and the user tries to create another note named `plan`
- **THEN** no file is created or replaced and the reason names the existing note

#### Scenario: A path as a name
- **WHEN** the user types `../outside` as a note's name
- **THEN** the name is refused and no file is written outside the scope's folder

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
A note's tab SHALL be titled with the note's name, without the `.md` suffix. When two open tabs would read the same, a note's tab SHALL be told apart by its section's label: the project's name, `General`, or for another project's note the label the `Other projects` section gives it; never by its folder's key. The note's breadcrumb SHALL read `Notes › <section> › <name>`, and its reading view's tab and breadcrumb SHALL read as the note's do. A note's tab and its reading view's tab SHALL carry the Notes mark, the rail's Notes glyph, in the tab's leading slot when the tab is wide enough to hold it; no other tab carries it, and a compare tab of a note keeps its Changes mark.

#### Scenario: A file in the notes that is not a note
- **WHEN** a file kept in the notes folder that is not a note, such as `attachments/empty.txt`, opens in a tab
- **THEN** its tab keeps its file name, extension included: `empty.txt`
- **AND** it saves and wraps as an ordinary file: it follows `editor.autosave` and `editor.wrap`, shows the unsaved dot, asks before closing unsaved and gets the save-time fixes; `notes.md.txt` and `old/x.md` in a scope's subfolder are such files

#### Scenario: Two notes of one name
- **WHEN** the project `taskflow`'s note `todo` and the General note `todo` are both open in `taskflow`
- **THEN** their tabs read `todo — taskflow` and `todo — General`, and the General one's breadcrumb reads `Notes › General › todo`

### Requirement: A note wraps its words
A note's tab SHALL open with word wrap on, whatever the editor's `editor.wrap` setting, and View > Word Wrap SHALL toggle wrap for that tab only.

#### Scenario: A long sentence in a note
- **WHEN** `editor.wrap` is `off` and the user opens a note and types a sentence wider than the editor
- **THEN** the sentence wraps at the editor's edge, and a project file opened afterwards does not wrap

### Requirement: Notes save themselves
A note with edits that are not yet on disk SHALL be written after the editor's autosave delay has passed without a further edit, whatever the value of `editor.autosave`. The write SHALL store the buffer as it is, without formatting or save-time fixes. Closing the note's tab, switching or closing its project, and quitting SHALL write it first and SHALL NOT ask whether to save it.

#### Scenario: Autosave is off
- **WHEN** `editor.autosave` is `off`, the user types in a note and then stops
- **THEN** the note's file holds the new text once the autosave delay has passed, and a project file edited in the same session is still unsaved

#### Scenario: Closed straight after typing
- **WHEN** the user types in a note and closes its tab before the delay has passed
- **THEN** the tab closes without a prompt and the file holds the typed text

#### Scenario: Quit with an unwritten note
- **WHEN** the user quits within the delay after typing in a note and no other document is unsaved
- **THEN** microide exits without a save prompt and the file holds the typed text

### Requirement: A note that cannot be written is reported and kept
When writing a note fails, the failure SHALL be reported once with its reason, the tab SHALL keep the text, and from then until a write of it succeeds the note SHALL be treated as an unsaved document: its tab shows the dirty dot and closing it asks before discarding.

#### Scenario: The notes folder is read-only
- **WHEN** a note is edited while its folder cannot be written
- **THEN** one notification names the note and the reason, the text stays in the tab with the dirty dot, and closing the tab asks before discarding

### Requirement: The quick note is one chord away
The Quick Note command SHALL open the note named `notes` of the current project, creating it empty if the scope has none, and SHALL place the caret at the end of its text with the editor focused. Its default chord SHALL be `Ctrl+Shift+B` and SHALL work while a terminal has the keyboard. With no project open the command SHALL be unavailable and SHALL create no file, because an editor tab needs an open project.

#### Scenario: First use in a project
- **WHEN** the user presses the chord in a project that has no notes
- **THEN** the note `notes` is created in that project's scope and open, and typing appends to it

#### Scenario: From a terminal
- **WHEN** a terminal pane has the keyboard and the user presses the chord
- **THEN** the project's `notes` note is focused in the editor and the terminal's program receives no key

#### Scenario: No project is open
- **WHEN** the user presses the chord with no project open
- **THEN** no note is created or opened

#### Scenario: The quick note is already open
- **WHEN** the quick note is open in a background tab with text in it and the user presses the chord
- **THEN** that tab is focused with the caret after the last character and no second tab opens

### Requirement: Deleting a note moves it to the trash
Deleting a note SHALL move its file to the desktop trash, close its tab in every open project without a prompt, remove it from the list, and say in one notification that the note was moved to the trash. A note that could not be moved to the trash SHALL stay where it is, with the reason reported and no other notification.

#### Scenario: Delete an open note
- **WHEN** the user deletes a note that is open in a tab
- **THEN** the tab closes, the file is in the desktop trash and can be restored from it, the note is no longer listed, and one notification reads `Moved “plan” to the trash`

#### Scenario: The trash is unavailable
- **WHEN** moving the note to the trash fails
- **THEN** the file and its tab are unchanged and a notification gives the reason

### Requirement: Renaming a note renames its file
Renaming a note SHALL rename its file within its scope, keep its text and its unwritten edits, and re-point every open tab of it. Links to the note in other notes SHALL NOT be rewritten.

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
Until the Notes place is first shown or a note is first opened in a session, microide SHALL NOT read, watch or stat the notes folder and SHALL NOT allocate for notes. The one exception is the reminders record (see `note-reminders`): it SHALL be read once at startup, from the state directory and not the notes folder, and a note's file SHALL be read only to word a reminder that rings. With notes in use and nothing changing, a frame SHALL derive no damage from any notes surface, and no timer or wake SHALL exist on behalf of notes, except the one wall-clock alarm that exists only while a reminder is pending.

#### Scenario: A project with many notes that are never opened
- **WHEN** a project whose scope holds 500 notes is opened and the Notes place is never shown
- **THEN** no directory of the notes folder is read and no watch is placed on it

#### Scenario: Idle with the Notes place showing
- **WHEN** the Notes place is showing, every note is written and no file changes
- **THEN** a settled frame derives no damage and the process is not woken for notes

#### Scenario: Notes with no reminder
- **WHEN** microide starts with notes but an empty reminders record
- **THEN** the record is read once, and no alarm thread or timer exists
