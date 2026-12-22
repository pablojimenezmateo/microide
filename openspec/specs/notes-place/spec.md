# notes-place Specification

## Purpose
The Notes place is the sidebar panel that shows the notes tree. This spec fixes
its rows and their order, the filter, how notes and folders are created, renamed,
moved and deleted from it, which note a notes command acts on, and what it shows
when there is nothing to list.

## Requirements

### Requirement: Activating a row opens the note
Clicking a note's row, or pressing Enter on the selected row, SHALL open that note. A click SHALL leave the keyboard in the Notes place, as a click in the Files place does; Enter SHALL give the editor the keyboard. The rows SHALL be reachable and movable through with the keyboard as the other sidebar lists are.

#### Scenario: Enter on a row
- **WHEN** the row of the General note `ideas` is selected and the user presses Enter
- **THEN** `ideas` is open in the focused editor group and the editor has the keyboard

#### Scenario: A click on a row
- **WHEN** the user clicks the row of the note `plan` and presses F2
- **THEN** `plan` is open, and the rename prompt asks for `plan`'s new name

### Requirement: The list follows the open note
While the Notes place is showing, the row of the active tab's note SHALL be the selected row, with its folders expanded so that it shows: after a note is created, opened, renamed or moved, after a switch to its tab, when the place is shown, and when the filter changes or is cleared. A row the user moves to SHALL stay selected until one of those happens. While the place is hidden no work SHALL be done on its behalf.

#### Scenario: New Note from an open note
- **WHEN** `Work/notes` is the active tab, `General/todo` was selected earlier, and the user runs New Note
- **THEN** the row of `Work/notes` is selected and the prompt says the note is created in `Work`

#### Scenario: The filter is cleared
- **WHEN** `roadmap` is the active tab, the user filters for `todo` and presses Escape in the field
- **THEN** the row of `roadmap` is selected

#### Scenario: The place is shown again
- **WHEN** the user switches the sidebar to Files, opens `General/ideas` with `General` collapsed and shows the Notes place
- **THEN** `General` is expanded and the row of `ideas` is selected

### Requirement: A note is renamed and deleted from its row
The selected note SHALL be renamed through the name prompt, with its current name prefilled and selected, and deleted, from the keyboard and from the row's context menu. Delete SHALL act at once without a confirmation, because the note goes to the trash. After a delete from the list the keyboard SHALL stay in the list on the next row, also when the deleted note's tab was the active one.

#### Scenario: Rename
- **WHEN** the user starts a rename on `plan`, types `roadmap` and presses Enter
- **THEN** the row reads `roadmap` and stays selected

#### Scenario: Delete from the keyboard
- **WHEN** the row `plan` is selected and the user presses Delete
- **THEN** the row is removed, the next row is selected, and `plan.md` is in the desktop trash

#### Scenario: Delete the open note
- **WHEN** `plan` is the active tab, its row is selected with the keyboard in the list, and the user presses Delete
- **THEN** the tab closes, the keyboard stays in the list, and a second Delete deletes the next note

### Requirement: Enter in the filter opens the first match
While the filter field holds text, Enter SHALL open the first note listed at that moment, in the order the place lists them, and give the editor the keyboard; it SHALL NOT wait for a content search to finish. With no note listed Enter SHALL do nothing. In an empty field Enter SHALL move into the list.

#### Scenario: Enter opens the first match
- **WHEN** the user types `road` into the filter, `roadmap` is the first note listed, and the user presses Enter
- **THEN** `roadmap` is open and the editor has the keyboard

#### Scenario: Nothing matches
- **WHEN** the filter matches no note and the user presses Enter
- **THEN** nothing opens and the field keeps the keyboard

### Requirement: Go to Note finds what the filter finds
Quick Open's `!` mode, also opened by the `Go to Note…` command (`notes-go [query]`), SHALL find notes with the same search the place's filter runs: by name and content, over every folder, in the order the place lists them. Each row SHALL show the note's name and, dimmed, its folder path and the matching line. Its query and the filter's SHALL be two independent values: typing in either SHALL never change the other's text or matches. With an empty query it SHALL list the notes most recently modified, newest first. Enter SHALL open the note as a click on its row does.

#### Scenario: A note found from Quick Open
- **WHEN** the Notes filter holds `plan` and the user types `!road` in Quick Open
- **THEN** the picker lists `roadmap` with its folder path, and the filter still holds `plan` with its rows unchanged

#### Scenario: The filter does not seed the picker
- **WHEN** the Notes filter holds `plan` and the user types `!` in Quick Open
- **THEN** the picker's query is `!` and it lists the most recently modified notes

### Requirement: The filter never blocks typing
Typing in the filter field SHALL never wait for a search: name matches SHALL appear with the keystroke, content matches SHALL arrive afterwards, and a search for text that has since changed SHALL be abandoned and SHALL NOT replace newer results.

#### Scenario: Typing faster than the search
- **WHEN** the user types five characters quickly over a scope of 2 000 notes
- **THEN** every character appears without delay and the list ends showing the matches of the five-character text only

### Requirement: The list follows the folder while it is shown
While the Notes place is showing, a note or folder created, renamed, moved, modified or removed in a listed folder by any program, or by a sync, SHALL be reflected in the list without a user action. While the place is not showing, microide SHALL NOT watch the notes folder on its behalf.

#### Scenario: A note written by another program
- **WHEN** the Notes place is showing with `Work` expanded and another program writes `Work/imported.md`
- **THEN** `imported` appears under `Work`

#### Scenario: The place is hidden
- **WHEN** the user switches the sidebar to Files
- **THEN** no watch on the notes folder remains on behalf of the Notes place

### Requirement: The Notes place lists the notes folder as a tree
The Notes place SHALL show the notes folder as one tree: each folder a row that expands and collapses, its folders and notes indented under it. The tree SHALL be the same in every project. Which folders are expanded SHALL persist per project, and a folder never expanded in a project SHALL start collapsed. With no project open the place SHALL show no row and SHALL say that notes need an open project, because an editor tab needs one.

#### Scenario: Folders and root notes
- **WHEN** the notes folder holds the folders `General` and `Work`, the note `Work/plan` and the root note `notes`
- **THEN** the place lists `General` and `Work` as folders and `notes` as a note, and expanding `Work` shows `plan` under it

#### Scenario: No project is open
- **WHEN** the Notes place is shown with no project open
- **THEN** no row is shown and the place says to open a project

#### Scenario: An expanded folder stays expanded
- **WHEN** the user expands `Work`, closes the project and opens it again
- **THEN** `Work` is expanded when the Notes place is shown

### Requirement: A folder lists its folders, then its notes newest first
Inside the root and inside each folder, the folders SHALL be listed first, by name ignoring case, then the notes, ordered by last modification with the most recent first, and by name where two are equal. `attachments`, hidden entries and any file that is not Markdown SHALL NOT be listed. A note's row SHALL show its name without the `.md` suffix.

#### Scenario: Editing a note moves it up
- **WHEN** a folder lists `a`, `b`, `c` and the user edits `c` and the note is written
- **THEN** it lists `c`, `a`, `b`

#### Scenario: What a folder hides
- **WHEN** a folder holds `plan.md`, `attachments/`, `.hidden/` and the folder `old` with `x.md` in it
- **THEN** it lists the folder `old` and the note `plan`, and `old` expanded lists `x`

### Requirement: Folders are created, renamed and deleted from the tree
`New Folder` SHALL ask for a name in the name prompt and create the folder inside the selected folder, or beside the selected note, or at the root when nothing is selected. A folder SHALL be renamed through the name prompt, from the keyboard and from its row's menu, and its open notes' tabs SHALL follow. Deleting an empty folder SHALL act at once; deleting a folder that holds notes SHALL ask once, naming how many, and then move the folder to the desktop trash and close its notes' tabs.

#### Scenario: A folder inside a folder
- **WHEN** `Work` is selected and the user runs New Folder, types `Clients` and presses Enter
- **THEN** `Work/Clients` exists, `Work` is expanded and `Clients` is selected

#### Scenario: Renaming a folder with an open note
- **WHEN** `Work/plan` is open with unwritten edits and the user renames `Work` to `Job`
- **THEN** `Job/plan.md` holds the edits and the tab's breadcrumb reads `Notes › Job › plan`

#### Scenario: Deleting a folder with notes
- **WHEN** the user presses Delete on `Work`, which holds 12 notes, and confirms
- **THEN** `Work` is in the desktop trash with its 12 notes and their tabs are closed

### Requirement: A deleted folder's trash holds what its open notes showed
Before a folder moves to the trash, every tab of a note anywhere under it whose text differs from its file SHALL be written to it. If any of those writes fails, nothing SHALL be moved and the failure SHALL be reported.

#### Scenario: Deleting a folder straight after typing in a note under it
- **WHEN** `Alpha/draft` and `Alpha/sub/deep` are open with unsaved edits and the user deletes `Alpha` and confirms
- **THEN** `draft.md` and `sub/deep.md` in the trashed `Alpha` hold the typed text

#### Scenario: A note under the folder cannot be written
- **WHEN** writing the unsaved edits of a note under `Alpha` fails
- **THEN** `Alpha` stays where it is with its tabs open, and a notification gives the reason

### Requirement: A note or folder is moved by picking its new folder
`Move to Folder…` on a note's or folder's row, and the `notes-move [folder]` command, SHALL offer every folder and the root in a pick, filtered as the user types, and SHALL move the note or folder there. A move SHALL keep a note's text, unwritten edits and reminder and re-point its open tabs. A move onto an existing name, and a move of a folder into itself, SHALL be refused with the reason.

#### Scenario: Moving a note
- **WHEN** the user runs Move to Folder… on `General/acme` and picks `Work/Clients`
- **THEN** `Work/Clients/acme.md` exists, `General/acme.md` does not, and the open tab shows the same text

#### Scenario: The name is taken
- **WHEN** `Work` already holds a note `acme` and the user moves `General/acme` into `Work`
- **THEN** nothing moves and the reason names the existing note

### Requirement: One filter searches names and contents of every folder
The place SHALL have one filter field. While it holds text, the place SHALL list only the notes, in any folder at any depth, whose name contains the text, ignoring case, and the notes whose content contains it, each under its folders. A note matched by content SHALL show the first matching line under its name, trimmed around the match and wrapped to the sidebar's width, as part of the note's row. Escape in the field SHALL clear it and restore the tree as it was.

#### Scenario: A name match in a collapsed folder
- **WHEN** `Work` is collapsed, holds `roadmap`, and the user types `road`
- **THEN** `Work` is listed expanded with `roadmap` under it

#### Scenario: A content match
- **WHEN** the user types `invoice` and only the text of `General/todo` contains it
- **THEN** `General` lists `todo` with the line that contains `invoice` under it

#### Scenario: Unwritten text is searched
- **WHEN** the user types a word into an open note and filters for it before the note is written
- **THEN** that note is listed

### Requirement: A folder with no match is not listed under a filter
While the filter holds text and its search has finished, a folder with no matching note at any depth SHALL NOT be listed. While the search runs, the folders that were listed SHALL stay, so the list does not jump. When nothing matches anywhere the one no-match row SHALL be shown. Clearing the filter SHALL list the tree again, each folder expanded or collapsed as it was before.

#### Scenario: One folder matches
- **WHEN** only `General` holds a note whose name contains `ide` and the user types `ide`
- **THEN** the list shows `General` and `ideas`, and no other folder

#### Scenario: The filter is cleared
- **WHEN** `General` was collapsed, the user filters for `road` and then clears the field
- **THEN** the tree is listed again and `General` is collapsed

### Requirement: An empty folder says so in one line
An expanded folder with no notes and no folders SHALL show one empty-state row with the New Note action. An empty notes folder SHALL show one row saying there are no notes yet, with New Note. With a filter that matches nothing, the place SHALL show one row saying that no notes match, and no action.

#### Scenario: No notes at all
- **WHEN** the Notes place is shown and the notes folder is empty
- **THEN** one line says there are no notes yet, with a New Note action

#### Scenario: No match
- **WHEN** the filter text matches no name and no content
- **THEN** one line says that no notes match, in the normal text tone

### Requirement: A note is created by naming it in the selected folder
The New Note action SHALL ask for the note's name in the same name prompt the Files place uses for a new file. Enter SHALL create the note and open it; Escape SHALL create nothing. Run without a folder, it SHALL create the note in the selected folder, or in the folder of the selected note, or at the root when no row is selected, and the prompt SHALL say which. With no project open New Note SHALL be unavailable.

#### Scenario: New note at the root
- **WHEN** no row is selected, the user runs New Note, types `plan` and presses Enter
- **THEN** the note `plan` exists at the root, is listed first among the root's notes and is open

#### Scenario: New note in a folder
- **WHEN** a row of `General` is selected and the user runs New Note, types `ideas2` and presses Enter
- **THEN** `ideas2` is created in `General`

#### Scenario: Cancelled
- **WHEN** the user runs New Note and presses Escape
- **THEN** the prompt closes and no file is created

### Requirement: A notes command acts on the note in hand
`notes-rename`, `notes-delete`, `notes-move`, `notes-remind`, `notes-remind-clear` and `Note History…`, run without naming a note, SHALL act on the row whose menu is open; else, while the Notes place has the keyboard, on its selected row and on nothing else; else on the active note tab; else on the selected row of the Notes place. A command run from an overlay SHALL act as if run from the surface that had the keyboard before the overlay opened. A command with nothing to act on SHALL be unavailable and SHALL be refused with the reason.

#### Scenario: The keyboard is in one note while another is selected
- **WHEN** `plan` is open in the editor and has the keyboard, the Notes place still has `own` selected, and the user runs `notes-delete`
- **THEN** `plan` goes to the trash, one notification reads `Moved “plan” to the trash`, and `own` stays

#### Scenario: The keyboard is in the Notes place
- **WHEN** `plan` is open, the Notes place has the keyboard with `own` selected, and the user runs `notes-remind 2h`
- **THEN** `own` has the reminder and `plan` has none

#### Scenario: The selected row is not a note
- **WHEN** the Notes place has the keyboard, no note or folder is selected, and the user presses Delete while `plan` is open
- **THEN** nothing is deleted

### Requirement: One + button creates notes and folders at the root
The Notes place's header SHALL have one button, a +, that opens a menu with New Note and New Folder, and SHALL have no ⋯ button. Both items SHALL create at the root of the notes, whichever row is selected, and the name prompt SHALL say so. A right click on the empty area below the rows SHALL open the same two items. A folder's own menu SHALL create inside that folder. The commands `notes-new` and `notes-new-folder` SHALL take a folder, `/` for the root, and use the selected row's folder without one.

#### Scenario: A folder at the root with only folders listed
- **WHEN** the place lists only folders, one of them is selected, and the user picks New Folder from the + menu and names it `Home`
- **THEN** `Home` is made at the root, not in the selected folder

#### Scenario: The empty area
- **WHEN** the user right-clicks below the last row and picks New Folder
- **THEN** the prompt says that the folder is made in Notes
